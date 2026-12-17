// SPDX-License-Identifier: GPL-2.0-only
#include "simulated_transport.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace qvn::testing {

SimulatedTransport::SimulatedTransport(const Log& log, Peripheral& peripheral, const qvn_usb_description& description) :
    UsbTransport(log),
    _peripheral(peripheral),
    _description(description),
    _device([this](const std::stop_token& stop) { run(stop); })
{
}

SimulatedTransport::~SimulatedTransport()
{
    shut_down();
    _device.request_stop();
    _device.join();
}

qvn_usb_status SimulatedTransport::describe(qvn_usb_description& description)
{
    const std::lock_guard lock(_device_lock);
    if (_unplugged) {
        return QVN_USB_DISCONNECTED;
    }
    description = _description;
    return QVN_USB_OK;
}

void SimulatedTransport::unplug()
{
    const std::lock_guard lock(_device_lock);
    _unplugged = true;
    _work.notify_all();
}

void SimulatedTransport::stall(std::uint8_t endpoint)
{
    const std::lock_guard lock(_device_lock);
    _stalled.insert(endpoint);
    _work.notify_all();
}

std::uint8_t SimulatedTransport::alternate_of(std::uint8_t interface_number) const
{
    const std::lock_guard lock(_device_lock);
    const auto found = _alternates.find(interface_number);
    return found == _alternates.end() ? 0 : found->second;
}

std::size_t SimulatedTransport::pending() const
{
    const std::lock_guard lock(_device_lock);
    return _pending.size();
}

bool SimulatedTransport::asked_again(std::chrono::milliseconds within) const
{
    std::unique_lock lock(_device_lock);
    // The pass under way may have begun before this call.
    const std::uint64_t wanted = _passes + 2;
    return _passed.wait_for(lock, within, [&] { return _passes >= wanted; });
}

qvn_usb_status SimulatedTransport::start(Transfer& transfer)
{
    const std::lock_guard lock(_device_lock);
    if (_unplugged) {
        return QVN_USB_DISCONNECTED;
    }
    Pending pending{&transfer, std::nullopt};
    if (transfer.timeout().count() != 0) {
        pending.deadline = std::chrono::steady_clock::now() + transfer.timeout();
    }
    _pending.push_back(pending);
    _work.notify_all();
    return QVN_USB_OK;
}

void SimulatedTransport::abort(Transfer& transfer)
{
    const std::lock_guard lock(_device_lock);
    for (Pending& pending : _pending) {
        if (pending.transfer == &transfer) {
            pending.aborted = true;
        }
    }
    _work.notify_all();
}

qvn_usb_status SimulatedTransport::select_alternate(std::uint8_t interface_number, std::uint8_t alternate)
{
    const std::lock_guard lock(_device_lock);
    if (_unplugged) {
        return QVN_USB_DISCONNECTED;
    }
    _alternates[interface_number] = alternate;
    return QVN_USB_OK;
}

qvn_usb_status SimulatedTransport::reset_halt(std::uint8_t endpoint)
{
    const std::lock_guard lock(_device_lock);
    if (_unplugged) {
        return QVN_USB_DISCONNECTED;
    }
    _stalled.erase(endpoint);
    return QVN_USB_OK;
}

void SimulatedTransport::run(const std::stop_token& stop)
{
    std::unique_lock lock(_device_lock);
    while (!stop.stop_requested()) {
        std::vector<std::pair<Transfer*, Peripheral::Answer>> ended;
        // An endpoint answers in order; later transfers wait.
        std::set<std::uint8_t> waiting;
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(_pending, [&](const Pending& pending) {
            const qvn_usb_request& request = pending.transfer->request();
            std::optional<Peripheral::Answer> answer;
            if (_unplugged) {
                answer = {QVN_USB_DISCONNECTED, 0};
            }
            else if (pending.aborted) {
                answer = {QVN_USB_CANCELLED, 0};
            }
            else if (_stalled.contains(request.endpoint)) {
                answer = {QVN_USB_STALLED, 0};
            }
            else if (!waiting.contains(request.endpoint)) {
                answer = _peripheral.answer(request);
            }
            if (!answer && pending.deadline && now >= *pending.deadline) {
                answer = {QVN_USB_TIMED_OUT, 0};
            }
            if (!answer) {
                waiting.insert(request.endpoint);
                return false;
            }
            ended.emplace_back(pending.transfer, *answer);
            return true;
        });
        lock.unlock();
        for (const auto& [transfer, answer] : ended) {
            finish(*transfer, answer.status, answer.actual_length);
        }
        lock.lock();
        ++_passes;
        _passed.notify_all();
        // A silent device is asked again; new work wakes it.
        _work.wait_for(lock, stop, std::chrono::milliseconds(1), [] { return false; });
    }
}

}  // namespace qvn::testing
