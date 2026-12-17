// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// em28xx, si2168 and the Linux USB calls on a simulated EM28178 bridge. One case per argument.

#include "em28178.hpp"
#include "harness.h"

#include "support/check.hpp"
#include "support/chips.hpp"
#include "support/simulated_transport.hpp"
#include "usb/handle.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using qvn::testing::check;
using qvn::testing::eventually;
using qvn::testing::command_crc;
using qvn::testing::demodulator_firmware;
using qvn::testing::Em28178;
using qvn::testing::FirmwareFolder;
using qvn::testing::sound_image;
using qvn::testing::stream_endpoint;
using qvn::testing::SimulatedTransport;

namespace {

/// Writes nothing below an error.
const qvn::Log quiet(qvn::LogLevel::error);

/// A bridge, its transport and the driver code over it.
struct Rig {
    /// The simulated bridge.
    Em28178 bridge;
    /// The transport to it.
    std::unique_ptr<SimulatedTransport> transport = std::make_unique<SimulatedTransport>(quiet, bridge);
    /// The driver code over the transport.
    qvn_harness* harness;

    /// @param bulk Whether the stream is bulk, and not isochronous.
    explicit Rig(int bulk = 1) : harness(qvn_harness_open(qvn::handle_of(*transport), bulk)) {}
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
    /// Closes the driver code.
    ~Rig() { qvn_harness_close(harness); }

    /// @return What the stream has delivered so far.
    [[nodiscard]] qvn_stream_counts counts() const
    {
        qvn_stream_counts counts{};
        qvn_harness_stream_counts(harness, &counts);
        return counts;
    }
};

/// @param error An answer of the driver code.
/// @param name The name of an error.
/// @return Whether the answer is that error.
bool is(int error, std::string_view name)
{
    return qvn_harness_errno(error) == name;
}

/// A synchronous bulk read returns what arrived, gives up on silence and reports a device that left.
void synchronous_bulk()
{
    Rig rig;
    std::array<std::uint8_t, 188> data{};
    int actual = -1;
    check(qvn_harness_write_register(rig.harness, 0x5F, 0x01) >= 0, "the stream to be enabled");
    check(qvn_harness_bulk_read(rig.harness, stream_endpoint, data.data(), 188, 1000, &actual) == 0, "data to arrive");
    check(actual == 188 && data[0] == 0x47, "a whole packet");
    check(qvn_harness_write_register(rig.harness, 0x5F, 0x00) >= 0, "the stream to be disabled");
    const auto started = std::chrono::steady_clock::now();
    check(is(qvn_harness_bulk_read(rig.harness, stream_endpoint, data.data(), 188, 5, &actual), "ETIMEDOUT"), "silence to time out");
    check(actual == 0 && std::chrono::steady_clock::now() - started >= 5ms, "after the limit, with nothing");
    // Unplugged only once the read is waiting.
    std::jthread leaving([&rig] {
        static_cast<void>(eventually([&] { return rig.transport->pending() > 0; }));
        rig.transport->unplug();
    });
    check(is(qvn_harness_bulk_read(rig.harness, stream_endpoint, data.data(), 188, 5000, &actual), "ENODEV"), "removal to end the wait");
}

/// A device that answers a string request with whatever it is told to.
class StringDevice final : public qvn::testing::Peripheral {
public:
    /// What the device answers.
    std::vector<std::uint8_t> descriptor;

    /// @inheritdoc
    std::optional<Answer> answer(const qvn_usb_request& request) override
    {
        const auto length = std::min<std::size_t>(descriptor.size(), request.length);
        std::copy_n(descriptor.begin(), length, request.buffer + 0);
        return Answer{QVN_USB_OK, static_cast<std::uint32_t>(length)};
    }
};

/// String descriptors come from the device, so every length and type is distrusted.
void hostile_string_descriptors()
{
    StringDevice device;
    const auto transport = std::make_unique<SimulatedTransport>(quiet, device);
    qvn_harness* harness = qvn_harness_open(qvn::handle_of(*transport), 1);
    std::array<char, 8> text{};
    const auto read = [&](std::vector<std::uint8_t> bytes, std::size_t size = 8) {
        device.descriptor = std::move(bytes);
        text.fill('#');
        return qvn_harness_string(harness, 1, text.data(), size);
    };

    check(read({6, 3, 'A', 0, 'B', 0}) == 2 && std::string_view(text.data()) == "AB", "two characters");
    check(read({6, 3, 0xE9, 0, 'B', 1}) == 2 && std::string_view(text.data()) == "??", "anything outside ASCII masked");
    check(read({4, 3, 'A', 0, 'B', 0}) == 1 && std::string_view(text.data()) == "A", "the declared length to bound it");
    check(read({200, 3, 'A', 0}) == 1, "what arrived to bound a longer declaration");
    check(read({6, 3, 'A', 0, 'B', 0}, 2) == 1 && std::string_view(text.data()) == "A", "the buffer to bound it");
    check(read({5, 3, 'A', 0, 'B'}) == 1, "half a character to be dropped");
    check(is(read({6, 2, 'A', 0}), "EINVAL") && text[0] == 0, "another descriptor type to be refused");
    check(is(read({3}), "EINVAL"), "a one byte answer to be refused");
    check(is(qvn_harness_string(harness, 0, text.data(), 8), "EINVAL"), "index zero to be refused");
    qvn_harness_close(harness);
}

void registers()
{
    Rig rig;
    check(qvn_harness_write_register(rig.harness, 0x42, 0xA5) == 1, "a register write of one byte through em28xx");
    check(qvn_harness_read_register(rig.harness, 0x42) == 0xA5, "the value read back");
    std::array<std::uint8_t, 1> data{};
    std::uint32_t actual = 0;
    check(qvn_harness_control_urb(rig.harness, 0x42, data.data(), 1, &actual) == 0 && actual == 1 && data[0] == 0xA5,
          "the same value through a control URB");
}

void control_urb_whose_setup_states_another_length()
{
    Rig rig;
    std::array<std::uint8_t, 4> data{};
    std::uint32_t actual = 0;
    check(is(qvn_harness_control_urb_claiming(rig.harness, 0x42, data.data(), 1, 4, &actual), "EBADR"),
          "a setup that states more than its buffer to be refused");
    check(is(qvn_harness_control_urb_claiming(rig.harness, 0x42, data.data(), 4, 1, &actual), "EBADR"),
          "a setup that states less than its buffer to be refused");
    check(qvn_harness_control_urb(rig.harness, 0x42, data.data(), 1, &actual) == 0 && actual == 1,
          "a control URB whose setup states its buffer to be carried");
}

void interrupt_interval_of_a_high_speed_device()
{
    Rig rig;
    check(qvn_harness_interrupt_interval(rig.harness, 4) == 8, "an exponent of 4 to give 8 microframes");
    check(qvn_harness_interrupt_interval(rig.harness, 0) == 1, "an exponent below 1 to be taken as 1, as Linux does");
    check(qvn_harness_interrupt_interval(rig.harness, 20) == 32'768, "an exponent above 16 to be taken as 16, as Linux does");
}

void interface_index_below_zero()
{
    Rig rig;
    check(qvn_harness_interfaces_below_zero(rig.harness) == 0, "a negative interface index to name no interface");
}

void negative_packet_count_is_refused()
{
    Rig rig;
    check(is(qvn_harness_negative_packets(rig.harness), "EINVAL"), "a negative count of packets to be refused");
}

void a_length_the_buffer_cannot_hold_is_refused()
{
    Rig rig;
    check(is(qvn_harness_packets_past_buffer(rig.harness), "EPERM"), "packets that outsize their buffer to be refused");
    check(is(qvn_harness_negative_length(rig.harness), "EMSGSIZE"), "a negative length to be refused");
}

void resubmission_with_more_packets_is_refused()
{
    Rig rig(0);
    int first = -1;
    check(is(qvn_harness_resubmit_packets(rig.harness, 2, 8, &first), "EINVAL"), "more packets than the URB was made for to be refused");
    check(first == 0, "the first submission to be accepted");
    check(qvn_harness_resubmit_packets(rig.harness, 8, 2, &first) == 0, "fewer packets than the URB was made for to be accepted");
}

void endpoint_of_the_selected_setting_is_found()
{
    Rig rig;
    qvn_usb_transport* const transport = qvn::handle_of(*rig.transport);
    check(qvn_harness_endpoint_after_selecting(transport, 0) == 0, "the first setting to hold no endpoint");
    check(qvn_harness_endpoint_after_selecting(transport, 1) == 1, "the endpoint of the selected setting to be found");
}

void control_faults()
{
    Rig rig;
    std::array<std::uint8_t, 4> data{};
    rig.bridge.shortfall = 3;
    check(qvn_harness_control_read(rig.harness, 0, 0, data.data(), 4, 100) == 1, "a short read to answer its length");
    rig.bridge.shortfall = 0;
    check(is(qvn_harness_control_read(rig.harness, 9, 0, data.data(), 4, 100), "EPIPE"), "an unknown request to stall");
    check(qvn_harness_control_read(rig.harness, 0, 0, data.data(), 4, 100) == 4, "the next request to succeed");
    rig.bridge.silent = true;
    const auto started = std::chrono::steady_clock::now();
    check(is(qvn_harness_control_read(rig.harness, 0, 0, data.data(), 4, 5), "ETIMEDOUT"), "silence to time out");
    check(std::chrono::steady_clock::now() - started >= 5ms, "after the time limit");
    // em28xx_read_reg folds every failure it does not name into EIO.
    check(is(qvn_harness_read_register(rig.harness, 0), "EIO"), "em28xx to report a failed register read");
}

void stream(int bulk)
{
    Rig rig(bulk);
    check(qvn_harness_start_stream(rig.harness) == 0, "streaming to start");
    check(eventually([&] { return rig.counts().completions >= 20; }), "twenty completions");
    qvn_harness_stop_stream(rig.harness);
    const qvn_stream_counts stopped = rig.counts();
    check(rig.transport->asked_again(), "the device to be asked again");
    check(rig.counts().completions == stopped.completions, "no completion after the stop");
    check(stopped.bytes > 0 && stopped.misaligned == 0, "transport packets");
    // URBs killed at the stop are not counted as errors.
    check(stopped.errors == 0, "no error");
}

/// The bridge numbers its packets, so every one it makes must arrive, in order, whichever buffers carry them.
void stream_loses_nothing(int bulk)
{
    Rig rig(bulk);
    rig.bridge.pace = 2ms;
    check(qvn_harness_start_stream(rig.harness) == 0, "streaming to start");
    check(eventually([&] { return rig.counts().completions >= 200; }), "two hundred completions");
    qvn_harness_stop_stream(rig.harness);
    const qvn_stream_counts stopped = rig.counts();
    check(stopped.packets >= 200, "packets in every completion");
    check(stopped.gaps == 0, "no packet to be lost or reordered");
    check(stopped.misaligned == 0 && stopped.errors == 0, "transport packets and no error");
}

void bulk_stream() { stream(1); }
void isochronous_stream() { stream(0); }
void bulk_stream_loses_nothing() { stream_loses_nothing(1); }
void isochronous_stream_loses_nothing() { stream_loses_nothing(0); }

void silent_stream_stops()
{
    Rig rig;
    rig.bridge.no_signal = true;
    check(qvn_harness_start_stream(rig.harness) == 0, "streaming to start");
    check(rig.transport->asked_again(), "the device to be asked");
    check(rig.counts().completions == 0, "no data without a signal");
    qvn_harness_stop_stream(rig.harness);
    check(rig.counts().completions == 0, "the stop to return with nothing delivered");
}

/// A blocking USB call must give the global lock up, or the completion it waits for cannot run.
void control_read_under_a_lock_while_streaming()
{
    Rig rig;
    rig.bridge.pace = 500us;
    check(qvn_harness_start_stream(rig.harness) == 0, "streaming to start");
    std::array<std::uint8_t, 4> data{};
    std::atomic<int> failed = 0;
    {
        // A second reader holding nothing, so the two callers meet.
        const std::jthread other([&] {
            std::array<std::uint8_t, 4> mine{};
            for (int round = 0; round < 200; ++round) {
                failed += qvn_harness_control_read(rig.harness, 0, 0, mine.data(), 4, 1000) != 4;
            }
        });
        for (int round = 0; round < 200; ++round) {
            failed += qvn_harness_control_read_locked(rig.harness, data.data(), 4) != 4;
        }
    }
    check(failed == 0, "every read to be answered");
    const std::uint64_t before = rig.counts().completions;
    check(eventually([&] { return rig.counts().completions > before + 5; }), "the stream to go on afterwards");
    qvn_harness_stop_stream(rig.harness);
}

void stalled_stream_recovers()
{
    Rig rig;
    check(qvn_harness_start_stream(rig.harness) == 0, "streaming to start");
    check(eventually([&] { return rig.counts().bytes > 0; }), "data");
    rig.transport->stall(stream_endpoint);
    check(eventually([&] { return is(rig.counts().last_error, "EPIPE"); }), "the stall to reach the driver");
    check(qvn_harness_clear_stream_halt(rig.harness) == 0, "the halt to clear");
    const std::uint64_t before = rig.counts().bytes;
    check(eventually([&] { return rig.counts().bytes > before; }), "data again");
    qvn_harness_stop_stream(rig.harness);
}

void removed_while_streaming()
{
    Em28178 bridge;
    auto transport = std::make_unique<SimulatedTransport>(quiet, bridge);
    qvn_harness* harness = qvn_harness_open(qvn::handle_of(*transport), 1);
    const auto counts = [&] {
        qvn_stream_counts value{};
        qvn_harness_stream_counts(harness, &value);
        return value;
    };
    check(qvn_harness_start_stream(harness) == 0, "streaming to start");
    check(eventually([&] { return counts().bytes > 0; }), "data");
    transport->unplug();
    check(eventually([&] { return transport->pending() == 0; }), "every transfer to end");
    check(transport->asked_again(), "the transport to pass once more");
    const qvn_stream_counts gone = counts();
    check(transport->asked_again(), "the transport to pass again");
    check(counts().completions == gone.completions, "em28xx not to resubmit to a device that left");
    // em28xx returns on ESHUTDOWN, so later calls see removal.
    check(is(qvn_harness_read_register(harness, 0), "ENODEV"), "register reads to say the device left");
    qvn_harness_stop_stream(harness);
    qvn_harness_close(harness);
    transport.reset();

    // A returning device is a new transport and device.
    Rig returned;
    check(qvn_harness_start_stream(returned.harness) == 0, "the device that came back to stream");
    check(eventually([&] { return returned.counts().bytes > 0; }), "data from it");
    qvn_harness_stop_stream(returned.harness);
}

/// Attaches and initialises the chips behind the bridge with a firmware folder in a given state.
/// @param prepare Puts the firmware folder in the state.
/// @param expected The name of the error the initialisation answers, or "0".
/// @param boots Whether the demodulator boots.
/// @param give_folder Whether the kernel side is told of the folder.
void initialise(const std::function<void(const FirmwareFolder&)>& prepare, std::string_view expected, bool boots,
                bool give_folder = true)
{
    const FirmwareFolder folder;
    prepare(folder);
    qvn_kernel_start(give_folder ? folder.path().c_str() : nullptr);
    qvn::testing::SimulatedDemodulator demodulator(command_crc(sound_image()));
    qvn::testing::ReadyChip tuner({});
    Rig rig;
    rig.bridge.place(qvn::testing::demodulator_address, demodulator);
    rig.bridge.place(qvn::testing::tuner_address, tuner);
    int initialised = 1;
    check(qvn_harness_attach_chips(rig.harness, &initialised) == QVN_ATTACH_COMPLETE, "both chips to attach over the bridge");
    check(is(initialised, expected), std::string("the initialisation to answer ") + std::string(expected) + ", got " + qvn_harness_errno(initialised));
    check(demodulator.booted == boots, "the demodulator to boot only a sound image");
}

void sound_firmware()
{
    initialise([](const FirmwareFolder& folder) { folder.write(sound_image()); }, "0", true);
}

void damaged_firmware()
{
    initialise([](const FirmwareFolder& folder) {
        std::vector<std::uint8_t> image = sound_image();
        image[200] ^= 0x01;
        folder.write(image);
    }, "EIO", false);
}

void missing_firmware()
{
    initialise([](const FirmwareFolder&) {}, "ENOENT", false);
}

void no_firmware_folder()
{
    initialise([](const FirmwareFolder& folder) { folder.write(sound_image()); }, "ENOENT", false, false);
}

void truncated_firmware()
{
    initialise([](const FirmwareFolder& folder) {
        const std::vector<std::uint8_t> image = sound_image();
        folder.write(std::span(image).first(101));
    }, "EINVAL", false);
}

void firmware_that_is_a_folder()
{
    initialise([](const FirmwareFolder& folder) { std::filesystem::create_directory(folder.path() / demodulator_firmware); }, "EINVAL", false);
}

void chips_behind_a_removed_device()
{
    qvn::testing::ReadyChip demodulator(qvn::testing::si2168_b40);
    Rig rig;
    rig.bridge.place(qvn::testing::demodulator_address, demodulator);
    rig.transport->unplug();
    int initialised = 1;
    check(qvn_harness_attach_chips(rig.harness, &initialised) == QVN_ATTACH_NO_DEMODULATOR, "no chip behind a device that left");
    check(demodulator.reads == 0, "nothing to reach it");
}

/// What a device answers is input from outside: the drivers must refuse it or work, never break.
void hostile_chip_answers()
{
    const FirmwareFolder folder;
    folder.write(sound_image());
    qvn_kernel_start(folder.path().c_str());
    constexpr int seeds = 40;
    int damaged = 0;
    int complete = 0;
    int refused = 0;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed) {
        qvn::testing::SimulatedDemodulator demodulator(command_crc(sound_image()));
        qvn::testing::SimulatedTuner tuner;
        qvn::testing::CorruptingChip hostile_demodulator(demodulator, seed);
        qvn::testing::CorruptingChip hostile_tuner(tuner, seed * 7919);
        Rig rig;
        rig.bridge.place(qvn::testing::demodulator_address, hostile_demodulator);
        rig.bridge.place(qvn::testing::tuner_address, hostile_tuner);
        int initialised = 1;
        const qvn_attach reached = qvn_harness_attach_chips(rig.harness, &initialised);
        complete += reached == QVN_ATTACH_COMPLETE;
        refused += reached == QVN_ATTACH_NO_DEMODULATOR || reached == QVN_ATTACH_NO_TUNER;
        damaged += hostile_demodulator.damaged + hostile_tuner.damaged;
    }
    // Both outcomes must occur, or the damage reaches nothing.
    check(complete + refused == seeds, "every run to end in an attach or a refusal");
    check(damaged > seeds && complete > 0 && refused > 0,
          std::format("damage on both paths: {} answers, {} complete, {} refused", damaged, complete, refused));
}

/// Starts the kernel without firmware before a case that does not name a folder itself.
/// @param body The case.
/// @return The case, started.
std::function<void()> started(void (*body)())
{
    return [body] {
        qvn_kernel_start(nullptr);
        body();
    };
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"registers", started(registers)},
        {"control_urb_whose_setup_states_another_length", started(control_urb_whose_setup_states_another_length)},
        {"interrupt_interval_of_a_high_speed_device", started(interrupt_interval_of_a_high_speed_device)},
        {"interface_index_below_zero", started(interface_index_below_zero)},
        {"negative_packet_count_is_refused", started(negative_packet_count_is_refused)},
        {"a_length_the_buffer_cannot_hold_is_refused", started(a_length_the_buffer_cannot_hold_is_refused)},
        {"resubmission_with_more_packets_is_refused", started(resubmission_with_more_packets_is_refused)},
        {"endpoint_of_the_selected_setting_is_found", started(endpoint_of_the_selected_setting_is_found)},
        {"control_faults", started(control_faults)},
        {"bulk_stream", started(bulk_stream)},
        {"isochronous_stream", started(isochronous_stream)},
        {"bulk_stream_loses_nothing", started(bulk_stream_loses_nothing)},
        {"isochronous_stream_loses_nothing", started(isochronous_stream_loses_nothing)},
        {"silent_stream_stops", started(silent_stream_stops)},
        {"stalled_stream_recovers", started(stalled_stream_recovers)},
        {"control_read_under_a_lock_while_streaming", started(control_read_under_a_lock_while_streaming)},
        {"removed_while_streaming", started(removed_while_streaming)},
        {"chips_behind_a_removed_device", started(chips_behind_a_removed_device)},
        {"sound_firmware", sound_firmware},
        {"damaged_firmware", damaged_firmware},
        {"missing_firmware", missing_firmware},
        {"no_firmware_folder", no_firmware_folder},
        {"truncated_firmware", truncated_firmware},
        {"firmware_that_is_a_folder", firmware_that_is_a_folder},
        {"hostile_chip_answers", hostile_chip_answers},
        {"synchronous_bulk", synchronous_bulk},
        {"hostile_string_descriptors", hostile_string_descriptors},
    });
}
