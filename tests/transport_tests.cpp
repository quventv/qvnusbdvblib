// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The rules of UsbTransport, on a simulated device. One case per argument.

#include "support/captured_error.hpp"
#include "support/check.hpp"
#include "support/simulated_transport.hpp"
#include "usb/libusb_transport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numeric>
#include <optional>
#include <semaphore>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using qvn::Transfer;
using qvn::testing::check;
using qvn::testing::eventually;
using qvn::testing::Peripheral;
using qvn::testing::SimulatedTransport;

namespace {

/// Writes nothing below an error.
const qvn::Log quiet(qvn::LogLevel::error);

/// The endpoint the stream arrives on.
constexpr std::uint8_t stream_endpoint = 0x84;
/// The setup of a control read of eight bytes.
constexpr std::array<std::uint8_t, 8> read_setup{0xC0, 0, 0, 0, 0, 0, 8, 0};
/// The setup of a control write of eight bytes.
constexpr std::array<std::uint8_t, 8> write_setup{0x40, 0, 0, 0, 0, 0, 8, 0};

/// Fills what it is asked for with a counter, unless told to stay silent or to answer short.
class Counter final : public Peripheral {
public:
    /// Whether the device answers nothing.
    std::atomic<bool> silent = false;
    /// Whether a control transfer has reached the device.
    std::atomic<bool> asked_for_control = false;
    /// How many bytes short an answer falls.
    std::atomic<std::uint32_t> shortfall = 0;
    /// The bytes of the last write.
    std::vector<std::uint8_t> received;

    /// @inheritdoc
    std::optional<Answer> answer(const qvn_usb_request& request) override
    {
        if (request.type == QVN_USB_CONTROL) {
            asked_for_control = true;
        }
        if (silent) {
            return std::nullopt;
        }
        const std::uint32_t length = request.length - std::min(request.length, shortfall.load());
        const bool to_host = (request.type == QVN_USB_CONTROL ? request.setup[0] : request.endpoint) & 0x80;
        if (!to_host) {
            received.assign(request.buffer, request.buffer + request.length);
        }
        else {
            std::iota(request.buffer, request.buffer + length, _next);
            _next = static_cast<std::uint8_t>(_next + 1);
        }
        for (std::uint32_t index = 0; index < request.packet_count; ++index) {
            request.packets[index].actual_length = index == 1 ? 0 : request.packets[index].length;
            request.packets[index].status = index == 1 ? QVN_USB_OVERFLOW : QVN_USB_OK;
        }
        return Answer{QVN_USB_OK, length};
    }

private:
    /// The byte the next answer starts counting from.
    std::uint8_t _next = 1;
};

/// A bulk read of the stream endpoint.
/// @param buffer Where the bytes go.
/// @return The request.
qvn_usb_request bulk_read(std::span<std::uint8_t> buffer)
{
    qvn_usb_request request{};
    request.type = QVN_USB_BULK;
    request.endpoint = stream_endpoint;
    request.buffer = buffer.data();
    request.length = static_cast<std::uint32_t>(buffer.size());
    return request;
}

/// One bulk read that records how it ended.
struct Read {
    /// Where the bytes go.
    std::array<std::uint8_t, 64> buffer{};
    /// The transfer.
    std::shared_ptr<Transfer> transfer = std::make_shared<Transfer>();
    /// How many times the read has completed.
    std::atomic<int> completions = 0;
    /// How the last completion ended.
    std::atomic<qvn_usb_status> status = QVN_USB_FAILED;
    /// The bytes of the last completion.
    std::atomic<std::uint32_t> length = 0;

    /// Submits the read.
    /// @param transport The transport.
    /// @param timeout The time the device has, zero for no limit.
    /// @return Whether the transport accepted it.
    qvn_usb_status submit(qvn::UsbTransport& transport, std::chrono::milliseconds timeout = 0ms)
    {
        return transport.submit(transfer, bulk_read(buffer), timeout, [this](qvn_usb_status ended, std::uint32_t actual) {
            status = ended;
            length = actual;
            ++completions;
        });
    }
};

void control_round_trip()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 8> data{};
    std::uint32_t length = 0;
    check(transport.control(read_setup, data, 100ms, length) == QVN_USB_OK && length == 8, "a read of eight bytes");
    check(data[0] == 1 && data[7] == 8, "the bytes of the device");
    std::array<std::uint8_t, 8> out{8, 7, 6, 5, 4, 3, 2, 1};
    check(transport.control(write_setup, out, 100ms, length) == QVN_USB_OK, "a write");
    check(device.received == std::vector<std::uint8_t>(out.begin(), out.end()), "the device to receive the bytes");
}

void short_read()
{
    Counter device;
    device.shortfall = 5;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 8> data{};
    std::uint32_t length = 0;
    check(transport.control(read_setup, data, 100ms, length) == QVN_USB_OK && length == 3, "a short control read to succeed with three bytes");
    Read read;
    check(read.submit(transport) == QVN_USB_OK, "the bulk read to be accepted");
    check(eventually([&] { return read.completions == 1; }), "one completion");
    check(read.status == QVN_USB_OK && read.length == 59, "a short bulk read to report its length");
}

void silent_control_times_out()
{
    Counter device;
    device.silent = true;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 8> data{};
    std::uint32_t length = 7;
    const auto started = std::chrono::steady_clock::now();
    check(transport.control(read_setup, data, 60ms, length) == QVN_USB_TIMED_OUT && length == 0, "a time out with no bytes");
    check(std::chrono::steady_clock::now() - started >= 60ms, "the whole time limit to pass");
}

void control_whose_setup_names_another_length_is_refused()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::uint32_t length = 7;
    std::array<std::uint8_t, 4> shorter{};
    std::array<std::uint8_t, 16> longer{};
    check(transport.control(read_setup, shorter, 100ms, length) == QVN_USB_REFUSED && length == 0, "a buffer shorter than the setup names to be refused");
    check(transport.control(read_setup, longer, 100ms, length) == QVN_USB_REFUSED && length == 0, "a buffer longer than the setup names to be refused");
    std::array<std::uint8_t, 8> exact{};
    check(transport.control(read_setup, exact, 100ms, length) == QVN_USB_OK && length == 8, "a buffer of the length the setup names to go through");
}

void completions_on_their_own_thread()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::atomic<int> running = 0;
    std::atomic<int> overlaps = 0;
    std::atomic<int> done = 0;
    std::atomic<bool> own_thread = true;
    const auto submitter = std::this_thread::get_id();
    std::array<std::array<std::uint8_t, 16>, 16> buffers{};
    std::vector<std::shared_ptr<Transfer>> transfers;
    for (auto& buffer : buffers) {
        transfers.push_back(std::make_shared<Transfer>());
        check(transport.submit(transfers.back(), bulk_read(buffer), 0ms, [&](qvn_usb_status, std::uint32_t) {
            overlaps += running++ != 0;
            own_thread = own_thread && transport.on_completion_thread() && std::this_thread::get_id() != submitter;
            std::this_thread::yield();
            --running;
            ++done;
        }) == QVN_USB_OK, "every submission to be accepted");
    }
    check(eventually([&] { return done == 16; }), "sixteen completions");
    check(overlaps == 0 && own_thread, "completions one at a time on the completion thread");
    check(!transport.on_completion_thread(), "the submitter not to be taken for it");
}

void resubmission_keeps_order()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 4> buffer{};
    const auto transfer = std::make_shared<Transfer>();
    std::vector<int> seen;
    std::atomic<bool> finished = false;
    std::function<void(qvn_usb_status, std::uint32_t)> completion = [&](qvn_usb_status status, std::uint32_t) {
        check(status == QVN_USB_OK, "each round to succeed");
        seen.push_back(buffer[0]);
        if (seen.size() == 50) {
            finished = true;
            return;
        }
        check(transport.submit(transfer, bulk_read(buffer), 0ms, completion) == QVN_USB_OK, "a completion to submit again");
    };
    check(transport.submit(transfer, bulk_read(buffer), 0ms, completion) == QVN_USB_OK, "the first submission");
    check(eventually([&] { return finished.load(); }), "fifty rounds");
    transport.kill(transfer);
    std::vector<int> expected(50);
    std::iota(expected.begin(), expected.end(), 1);
    check(seen == expected, "the rounds in order");
}

void blocking_calls_refused_in_completion()
{
    // Declared first: it must outlive the completion thread.
    std::binary_semaphore done(0);
    Counter device;
    SimulatedTransport transport(quiet, device);
    Read other;
    std::array<std::uint8_t, 4> buffer{};
    const auto transfer = std::make_shared<Transfer>();
    check(transport.submit(transfer, bulk_read(buffer), 0ms, [&](qvn_usb_status, std::uint32_t) {
        std::array<std::uint8_t, 8> data{};
        std::uint32_t length = 0;
        check(transport.control(read_setup, data, 100ms, length) == QVN_USB_REFUSED, "a control transfer to be refused");
        check(transport.set_interface(0, 1) == QVN_USB_REFUSED, "set_interface to be refused");
        check(transport.clear_halt(stream_endpoint) == QVN_USB_REFUSED, "clear_halt to be refused");
        // Waiting here for a completion would never end.
        check(other.submit(transport) == QVN_USB_OK, "a submission to be allowed");
        transport.kill(other.transfer);
        done.release();
    }) == QVN_USB_OK, "the submission");
    check(done.try_acquire_for(2s), "the completion to return");
    check(eventually([&] { return other.completions == 1; }), "the transfer killed from a completion to end");
}

void kill_from_a_completion_writes_no_refusal()
{
    // Declared first: it must outlive the completion thread.
    std::binary_semaphore done(0);
    Counter device;
    SimulatedTransport transport(quiet, device);
    Read other;
    std::array<std::uint8_t, 4> buffer{};
    const auto transfer = std::make_shared<Transfer>();
    const std::string written = qvn::testing::captured_error([&] {
        check(transport.submit(transfer, bulk_read(buffer), 0ms, [&](qvn_usb_status, std::uint32_t) {
            check(other.submit(transport) == QVN_USB_OK, "a submission to be allowed");
            transport.kill(other.transfer);
            done.release();
        }) == QVN_USB_OK, "the submission");
        check(done.try_acquire_for(2s), "the completion to return");
        check(eventually([&] { return other.completions == 1; }), "the transfer killed from a completion to end");
    });
    check(written.find("refused") == std::string::npos, "a kill from a completion, which only asks, to write no refusal");
}

/// A log whose window is measured by a clock the case moves, so that no case waits for one.
struct TimedLog {
    /// The time the log reads.
    std::shared_ptr<std::chrono::steady_clock::time_point> now = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());
    /// The log, whose window follows the time above.
    qvn::Log log{qvn::LogLevel::info, std::make_shared<qvn::RepeatLimit>(1s, [clock = now] { return *clock; })};

    /// Moves the time forward.
    /// @param time How far.
    void advance(std::chrono::milliseconds time) const { *now += time; }
};

/// @param written Text.
/// @param line A line.
/// @return How many times the line occurs in the text.
std::size_t count_of(const std::string& written, std::string_view line)
{
    std::size_t found = 0;
    for (std::size_t at = written.find(line); at != std::string::npos; at = written.find(line, at + line.size())) {
        ++found;
    }
    return found;
}

void identical_warnings_are_written_five_times_a_window()
{
    const TimedLog timed;
    const qvn::Log& limited = timed.log;
    const std::string first = qvn::testing::captured_error([&] {
        for (int time = 0; time < 8; ++time) {
            limited.write(qvn::LogLevel::error, "the tuner answered {}", -5);
            limited.write(qvn::LogLevel::info, "tuner state: {}", "locked");
        }
        limited.write(qvn::LogLevel::warn, "another fault");
    });
    check(count_of(first, "error: the tuner answered -5") == 5, "an error to be written five times in its window");
    check(count_of(first, "info: tuner state: locked") == 8, "an information to be written every time");
    check(count_of(first, "warn: another fault") == 1, "another warning to have a count of its own");
    timed.advance(999ms);
    const std::string edge = qvn::testing::captured_error([&] { limited.write(qvn::LogLevel::error, "the tuner answered {}", -5); });
    check(edge.empty(), "a window that has not ended to hold the error back, got " + edge);
    timed.advance(1ms);
    const std::string next = qvn::testing::captured_error([&] { limited.write(qvn::LogLevel::error, "the tuner answered {}", -5); });
    check(next.find("error: the tuner answered -5 (4 more held back in the last window)") != std::string::npos,
          "the window that ended to write the error again with the count held back, the one held at its edge included, got " + next);
}

void a_held_count_outlives_the_forgetting_of_ended_windows()
{
    const TimedLog timed;
    const qvn::Log& limited = timed.log;
    // More lines than the log keeps, each written once.
    const auto many_lines = [&](std::string_view name) {
        for (std::size_t line = 0; line <= qvn::RepeatLimit::kept_lines; ++line) {
            limited.write(qvn::LogLevel::warn, "{} {}", name, line);
        }
    };
    const std::string burst = qvn::testing::captured_error([&] {
        for (int time = 0; time < 8; ++time) {
            limited.write(qvn::LogLevel::error, "the first fault");
            limited.write(qvn::LogLevel::error, "the second fault");
        }
        many_lines("a one-off fault");
    });
    check(count_of(burst, "the first fault") == 5 && count_of(burst, "the second fault") == 5, "five of the eight lines of each fault");
    timed.advance(2s);
    const std::string later = qvn::testing::captured_error([&] {
        limited.write(qvn::LogLevel::warn, "a fault that prompts the forgetting");
        limited.write(qvn::LogLevel::error, "the first fault");
        limited.write(qvn::LogLevel::warn, "a one-off fault {}", 0);
    });
    check(later.find("the first fault (3 more held back in the last window)") != std::string::npos,
          "the count held back to outlive the forgetting of the windows that ended, got " + later);
    check(later.find("a one-off fault 0 (") == std::string::npos && later.find("a one-off fault 0") != std::string::npos,
          "a line written once to come back with no count, got " + later);
    timed.advance(qvn::RepeatLimit::held_windows * 1s);
    const std::string forgotten = qvn::testing::captured_error([&] {
        many_lines("a second one-off fault");
        limited.write(qvn::LogLevel::error, "the second fault");
    });
    check(forgotten.find("error: the second fault") != std::string::npos && forgotten.find("held back") == std::string::npos,
          "a count older than the windows kept to be forgotten, got " + forgotten);
}

void lines_past_the_limit_of_a_window_are_counted_and_not_kept()
{
    const TimedLog timed;
    const auto write = [&](std::size_t number) { timed.log.write(qvn::LogLevel::warn, "fault {}", number); };
    const std::string burst = qvn::testing::captured_error([&] {
        for (std::size_t number = 0; number < qvn::RepeatLimit::new_lines + 10; ++number) {
            write(number);
        }
    });
    check(count_of(burst, "warn: fault ") == qvn::RepeatLimit::new_lines, "as many distinct lines as a window lets in");
    timed.advance(1s);
    const std::string next = qvn::testing::captured_error([&] { write(qvn::RepeatLimit::new_lines + 100); });
    check(next.find("warn: 10 other lines were held back past the limit of a window") != std::string::npos, "the refused lines counted, got " + next);
    check(next.find("warn: fault " + std::to_string(qvn::RepeatLimit::new_lines + 100)) != std::string::npos, "a new window to let a new line in");
}

void kill_waits_for_the_completion()
{
    Counter device;
    device.silent = true;
    SimulatedTransport transport(quiet, device);
    Read read;
    check(read.submit(transport) == QVN_USB_OK, "the submission");
    check(transport.asked_again(), "the silent device to be asked");
    check(read.completions == 0, "a silent device to keep the transfer waiting");
    transport.kill(read.transfer);
    check(read.completions == 1 && read.status == QVN_USB_CANCELLED, "the completion to have run when kill returns");
    transport.kill(read.transfer);
    check(read.completions == 1, "a second kill to do nothing");
    check(read.submit(transport) == QVN_USB_OK, "a killed transfer to be usable again");
    transport.kill(read.transfer);
}

void kill_stops_a_resubmitting_transfer()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 4> buffer{};
    for (int round = 0; round < 25; ++round) {
        const auto transfer = std::make_shared<Transfer>();
        std::atomic<int> completions = 0;
        std::function<void(qvn_usb_status, std::uint32_t)> completion = [&](qvn_usb_status status, std::uint32_t) {
            ++completions;
            if (status == QVN_USB_OK) {
                // Refused once a kill is waiting, which ends the chain.
                static_cast<void>(transport.submit(transfer, bulk_read(buffer), 0ms, completion));
            }
        };
        check(transport.submit(transfer, bulk_read(buffer), 0ms, completion) == QVN_USB_OK, "the submission");
        // The kill lands at a different depth of the chain.
        check(eventually([&] { return completions >= round % 4; }), "the chain to run");
        transport.kill(transfer);
        const int at_return = completions;
        check(transport.asked_again(), "the device to be asked again");
        check(completions == at_return, "no completion after kill returned");
    }
}

void busy_transfer()
{
    Counter device;
    device.silent = true;
    SimulatedTransport transport(quiet, device);
    Read read;
    check(read.submit(transport) == QVN_USB_OK, "the first submission");
    check(read.submit(transport) == QVN_USB_BUSY, "the second to be refused as busy");
    transport.kill(read.transfer);
    check(read.completions == 1, "one completion for the one accepted");
}

void endpoint_stall()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    transport.stall(stream_endpoint);
    Read read;
    check(read.submit(transport) == QVN_USB_OK && eventually([&] { return read.completions == 1; }), "a completion");
    check(read.status == QVN_USB_STALLED, "a stall");
    check(read.submit(transport) == QVN_USB_OK && eventually([&] { return read.completions == 2; }), "another completion");
    check(read.status == QVN_USB_STALLED, "the halt to stay until cleared");
    check(transport.clear_halt(stream_endpoint) == QVN_USB_OK, "the halt to clear");
    check(read.submit(transport) == QVN_USB_OK && eventually([&] { return read.completions == 3; }), "a third completion");
    check(read.status == QVN_USB_OK, "data after the halt is cleared");
}

void removal_and_return()
{
    Counter device;
    device.silent = true;
    auto transport = std::make_unique<SimulatedTransport>(quiet, device);
    std::array<Read, 5> reads;
    for (Read& read : reads) {
        check(read.submit(*transport) == QVN_USB_OK, "the submissions");
    }
    std::array<std::uint8_t, 8> data{};
    std::uint32_t length = 0;
    qvn_usb_status control = QVN_USB_OK;
    {
        const std::jthread waiting([&] { control = transport->control(read_setup, data, 0ms, length); });
        // Unplugged earlier, the control would be refused unwaited.
        check(eventually([&] { return device.asked_for_control.load(); }), "the control to reach the device");
        transport->unplug();
    }
    check(control == QVN_USB_DISCONNECTED, "a control transfer waiting without a limit to end");
    check(eventually([&] { return std::ranges::all_of(reads, [](const Read& read) { return read.completions == 1; }); }), "every completion");
    check(std::ranges::all_of(reads, [](const Read& read) { return read.status == QVN_USB_DISCONNECTED; }), "all to say the device is gone");
    check(reads[0].submit(*transport) == QVN_USB_DISCONNECTED, "no further submission");
    check(transport->clear_halt(stream_endpoint) == QVN_USB_DISCONNECTED && transport->set_interface(0, 1) == QVN_USB_DISCONNECTED, "no further request");
    transport.reset();

    device.silent = false;
    SimulatedTransport returned(quiet, device);
    check(reads[0].submit(returned) == QVN_USB_OK && eventually([&] { return reads[0].completions == 2; }), "the device that came back to answer");
    check(reads[0].status == QVN_USB_OK, "with data");
}

void destruction_with_transfers_under_way()
{
    Counter device;
    device.silent = true;
    std::array<Read, 8> reads;
    {
        SimulatedTransport transport(quiet, device);
        for (Read& read : reads) {
            check(read.submit(transport) == QVN_USB_OK, "the submissions");
        }
    }
    check(std::ranges::all_of(reads, [](const Read& read) { return read.completions == 1 && read.status == QVN_USB_CANCELLED; }),
          "every completion before the destructor returns");
}

void released_inside_its_completion()
{
    // Declared first: it must outlive the completion thread.
    std::binary_semaphore done(0);
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 4> buffer{};
    auto transfer = std::make_shared<Transfer>();
    const std::weak_ptr<Transfer> watch = transfer;
    check(transport.submit(transfer, bulk_read(buffer), 0ms, [&](qvn_usb_status, std::uint32_t) {
        transfer.reset();
        done.release();
    }) == QVN_USB_OK, "the submission");
    check(done.try_acquire_for(2s), "the completion");
    check(eventually([&] { return watch.expired(); }), "the transport to let the transfer go");
}

void isochronous_packets()
{
    // Declared first: it must outlive the completion thread.
    std::binary_semaphore done(0);
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 3 * 188> buffer{};
    std::array<qvn_usb_iso_packet, 3> packets{{{0, 188, 0, QVN_USB_FAILED}, {188, 188, 0, QVN_USB_FAILED}, {376, 188, 0, QVN_USB_FAILED}}};
    qvn_usb_request request = bulk_read(buffer);
    request.type = QVN_USB_ISOCHRONOUS;
    request.packets = packets.data();
    request.packet_count = 3;
    const auto transfer = std::make_shared<Transfer>();
    check(transport.submit(transfer, request, 0ms, [&](qvn_usb_status, std::uint32_t) { done.release(); }) == QVN_USB_OK, "the submission");
    check(done.try_acquire_for(2s), "the completion");
    check(packets[0].status == QVN_USB_OK && packets[0].actual_length == 188, "the first packet whole");
    check(packets[1].status == QVN_USB_OVERFLOW && packets[1].actual_length == 0, "the second with its own failure");
}

void isochronous_packets_past_the_buffer_are_refused()
{
    // Declared first: it must outlive the completion thread.
    std::binary_semaphore done(0);
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::array<std::uint8_t, 2 * 188> buffer{};
    std::array<qvn_usb_iso_packet, 3> packets{{{0, 188, 0, QVN_USB_FAILED}, {188, 188, 0, QVN_USB_FAILED}, {376, 188, 0, QVN_USB_FAILED}}};
    qvn_usb_request request = bulk_read(buffer);
    request.type = QVN_USB_ISOCHRONOUS;
    request.packets = packets.data();
    request.packet_count = 3;
    const auto transfer = std::make_shared<Transfer>();
    check(transport.submit(transfer, request, 0ms, [](qvn_usb_status, std::uint32_t) {}) == QVN_USB_REFUSED, "three packets in a buffer of two to be refused");
    request.packet_count = 2;
    check(transport.submit(transfer, request, 0ms, [&](qvn_usb_status, std::uint32_t) { done.release(); }) == QVN_USB_OK, "two packets in a buffer of two to be accepted");
    check(done.try_acquire_for(2s), "the completion");
    request.packets = nullptr;
    check(transport.submit(transfer, request, 0ms, [](qvn_usb_status, std::uint32_t) {}) == QVN_USB_REFUSED, "packets that are not given to be refused");
}

void many_threads()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    std::vector<std::jthread> threads;
    for (int thread = 0; thread < 4; ++thread) {
        threads.emplace_back([&, thread] {
            Read read;
            std::array<std::uint8_t, 8> data{};
            std::uint32_t length = 0;
            for (int round = 0; round < 100; ++round) {
                const qvn_usb_status submitted = read.submit(transport);
                check(submitted == QVN_USB_OK, "every submission after a kill to be accepted");
                if ((round + thread) % 2 == 0) {
                    check(transport.control(read_setup, data, 1000ms, length) == QVN_USB_OK, "control transfers to run beside");
                }
                transport.kill(read.transfer);
                check(read.completions == round + 1, "exactly one completion per submission");
            }
        });
    }
}

void an_alternate_setting_reaches_the_device()
{
    Counter device;
    SimulatedTransport transport(quiet, device);
    check(transport.alternate_of(0) == 0, "the first setting before any is chosen");
    check(transport.set_interface(0, 1) == QVN_USB_OK && transport.alternate_of(0) == 1, "the chosen setting");
    check(transport.set_interface(1, 2) == QVN_USB_OK && transport.alternate_of(1) == 2 && transport.alternate_of(0) == 1,
          "each interface to keep its own");
}

/// All that can be shown of the libusb transport without a device.
void libusb_refuses_an_absent_device()
{
    // No bus has 255 devices, so nothing sits here.
    const auto opened = qvn::LibusbTransport::open(quiet, 255, 255);
    check(!opened && !opened.error().empty(), "a refusal that says why");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"control_round_trip", control_round_trip},
        {"short_read", short_read},
        {"silent_control_times_out", silent_control_times_out},
        {"control_whose_setup_names_another_length_is_refused", control_whose_setup_names_another_length_is_refused},
        {"completions_on_their_own_thread", completions_on_their_own_thread},
        {"resubmission_keeps_order", resubmission_keeps_order},
        {"blocking_calls_refused_in_completion", blocking_calls_refused_in_completion},
        {"kill_from_a_completion_writes_no_refusal", kill_from_a_completion_writes_no_refusal},
        {"identical_warnings_are_written_five_times_a_window", identical_warnings_are_written_five_times_a_window},
        {"a_held_count_outlives_the_forgetting_of_ended_windows", a_held_count_outlives_the_forgetting_of_ended_windows},
        {"lines_past_the_limit_of_a_window_are_counted_and_not_kept", lines_past_the_limit_of_a_window_are_counted_and_not_kept},
        {"kill_waits_for_the_completion", kill_waits_for_the_completion},
        {"kill_stops_a_resubmitting_transfer", kill_stops_a_resubmitting_transfer},
        {"busy_transfer", busy_transfer},
        {"endpoint_stall", endpoint_stall},
        {"removal_and_return", removal_and_return},
        {"destruction_with_transfers_under_way", destruction_with_transfers_under_way},
        {"released_inside_its_completion", released_inside_its_completion},
        {"isochronous_packets", isochronous_packets},
        {"isochronous_packets_past_the_buffer_are_refused", isochronous_packets_past_the_buffer_are_refused},
        {"many_threads", many_threads},
        {"an_alternate_setting_reaches_the_device", an_alternate_setting_reaches_the_device},
        {"libusb_refuses_an_absent_device", libusb_refuses_an_absent_device},
    });
}
