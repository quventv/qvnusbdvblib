// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The whole chain on a simulated WinTV-soloHD: probe from descriptors, dvb-core's frontend thread and
/// demux, and the socket bridge. One case per argument.

#include "bridge/server.hpp"
#include "em28178.hpp"
#include "kernel_tuner.hpp"
#include "support/bridge_client.hpp"
#include "support/check.hpp"

#include <qvnusbdvb/kernel.h>

#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using nlohmann::json;
using qvn::KernelTuner;
using qvn::bridge::Signal;
using qvn::bridge::TuneRequest;
using qvn::bridge::TunerError;
using qvn::testing::check;
using qvn::testing::eventually;
using qvn::testing::Em28178;
using qvn::testing::SimulatedDemodulator;
using qvn::testing::SimulatedTransport;
using qvn::testing::SimulatedTuner;
using qvn::testing::solohd_description;
using qvn::testing::Streaming;

namespace {

/// Writes nothing below an error.
const qvn::Log quiet(qvn::LogLevel::error);
/// The DVB-T carrier the cases tune.
const TuneRequest channel{qvn::bridge::TerrestrialTune{.delivery = qvn::bridge::Delivery::dvbt, .frequency_hz = 498'000'000, .bandwidth_hz = 8'000'000}};

/// A simulated stick with its two chips.
struct Stick {
    /// The folder the firmware is read from.
    qvn::testing::FirmwareFolder firmware;
    /// The demodulator chip.
    SimulatedDemodulator demodulator{qvn::testing::command_crc(qvn::testing::sound_image())};
    /// The tuner chip.
    SimulatedTuner tuner_chip;
    /// The bridge the chips sit behind.
    Em28178 bridge;

    /// @param with_firmware Whether the kernel side is told of the firmware folder.
    explicit Stick(bool with_firmware = true)
    {
        firmware.write(qvn::testing::sound_image());
        bridge.place(qvn::testing::demodulator_address, demodulator);
        bridge.place(qvn::testing::tuner_address, tuner_chip);
        qvn_kernel_start(with_firmware ? firmware.path().c_str() : nullptr);
    }

    /// Plugs the stick in.
    /// @param description What the device describes itself as.
    /// @return The transport to it.
    [[nodiscard]] std::unique_ptr<SimulatedTransport> plug(const qvn_usb_description& description = solohd_description())
    {
        return std::make_unique<SimulatedTransport>(quiet, bridge, description);
    }
};

/// Checks that packets arrive whole and in order, whatever the sizes of the pieces.
class Continuity {
public:
    /// Takes the bytes that arrived and checks the packets they complete.
    /// @param bytes What arrived.
    void take(std::span<const std::uint8_t> bytes)
    {
        _rest.insert(_rest.end(), bytes.begin(), bytes.end());
        std::size_t offset = 0;
        for (; offset + 188 <= _rest.size(); offset += 188) {
            const std::uint8_t* packet = _rest.data() + offset;
            const std::uint32_t number = (std::uint32_t{packet[4]} << 24) | (std::uint32_t{packet[5]} << 16)
                | (std::uint32_t{packet[6]} << 8) | packet[7];
            broken += packet[0] != 0x47 || (_next.has_value() && number != *_next);
            _next = number + 1;
            ++packets;
        }
        _rest.erase(_rest.begin(), _rest.begin() + static_cast<std::ptrdiff_t>(offset));
    }

    /// How many whole packets arrived.
    std::uint64_t packets = 0;
    /// How many were out of order or did not start with the sync byte.
    std::uint64_t broken = 0;

private:
    /// The bytes of a packet that has not arrived whole.
    std::vector<std::uint8_t> _rest;
    /// The number the next packet must carry.
    std::optional<std::uint32_t> _next;
};

/// @param reception What the tuner answered.
/// @return The answer in words.
std::string describe(const std::expected<Signal, TunerError>& reception)
{
    return reception ? "signal " + std::to_string(static_cast<int>(*reception)) : "error " + std::to_string(static_cast<int>(reception.error()));
}

/// Waits for the tuner to lock.
/// @param tuner The tuner.
/// @return Whether it locked.
bool locks(KernelTuner& tuner)
{
    std::expected<Signal, TunerError> last = Signal::none;
    const bool locked = eventually([&] {
        last = tuner.signal();
        return last == Signal::locked;
    });
    if (!locked) {
        std::println(stderr, "no lock; the tuner last answered {}", describe(last));
    }
    return locked;
}

/// Reads until enough packets have arrived or ten seconds pass.
/// @param tuner The tuner.
/// @param packets How many packets to wait for.
/// @return What arrived.
Continuity stream(KernelTuner& tuner, std::uint64_t packets)
{
    Continuity continuity;
    std::vector<std::uint8_t> buffer(188 * 348);
    static_cast<void>(eventually([&] {
        const auto data = tuner.read(buffer);
        if (data) {
            continuity.take(std::span(buffer).first(data->length));
        }
        return !data || continuity.packets >= packets;
    }));
    return continuity;
}

void binds_from_descriptors()
{
    Stick stick;
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner.has_value(), "the driver to bind the device and register a tuner");
    if (tuner) {
        check((*tuner)->name() == "Silicon Labs Si2168", "the frontend of the demodulator driver, got " + (*tuner)->name());
        check((*tuner)->deliveries() == std::vector{qvn::bridge::Delivery::dvbt, qvn::bridge::Delivery::dvbt2, qvn::bridge::Delivery::dvbc},
              "the terrestrial and cable systems the demodulator lists");
    }
}

void refused_devices()
{
    Stick stick;
    const auto refuses = [&](qvn_usb_description description, const std::string& what) {
        const auto transport = stick.plug(description);
        check(!KernelTuner::open(quiet, *transport).has_value(), what + " to be refused");
    };
    qvn_usb_description description = solohd_description();
    description.product = 0x1234;
    refuses(description, "a device no driver lists");
    description = solohd_description();
    description.speed = QVN_USB_SPEED_FULL;
    refuses(description, "a device at full speed");
    description = solohd_description();
    description.alternates[0].endpoint_count = 0;
    refuses(description, "a device without a stream endpoint");
    description = solohd_description();
    description.alternate_count = 0;
    refuses(description, "a device without an interface");
    description = solohd_description();
    description.alternates[0].interface_number = 200;
    refuses(description, "an interface number past the limit");
    description = solohd_description();
    description.alternates[0].endpoint_count = 200;
    refuses(description, "more endpoints than a setting holds");
    description = solohd_description();
    description.alternate_count = 3;
    description.alternates[1] = description.alternates[0];
    description.alternates[1].interface_number = 1;
    description.alternates[2] = description.alternates[0];
    refuses(description, "settings of one interface that are apart");
    const auto transport = stick.plug();
    check(KernelTuner::open(quiet, *transport).has_value(), "the sound device still to bind afterwards");
}

void tunes_locks_and_streams()
{
    Stick stick;
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner.has_value(), "a tuner");
    if (!tuner) {
        return;
    }
    check((*tuner)->tune(channel).has_value(), "the tune");
    check(locks(**tuner), "a lock");
    check(stick.demodulator.booted, "the firmware to have been loaded by the frontend thread");
    const Continuity first = stream(**tuner, 10'000);
    check(first.packets >= 10'000 && first.broken == 0, "ten thousand packets in order");

    // Packets stay unread, as when a client stops between reads.
    check(transport->asked_again(), "packets to arrive unread");
    (*tuner)->stop();
    std::vector<std::uint8_t> buffer(188 * 348);
    const auto left = (*tuner)->read(buffer).value_or(qvn::bridge::TunerData{.length = 1});
    check(left.length == 0, "nothing of the stopped multiplex, got " + std::to_string(left.length) + " bytes");
    check(transport->asked_again(), "the transport to pass after the stop");
    check((*tuner)->read(buffer).value_or(qvn::bridge::TunerData{.length = 1}).length == 0, "nothing after a stop");

    check((*tuner)->tune(qvn::bridge::TerrestrialTune{.delivery = qvn::bridge::Delivery::dvbt2, .frequency_hz = 522'000'000, .bandwidth_hz = 8'000'000}).has_value(), "another channel");
    check(locks(**tuner), "a lock in DVB-T2");
    const Continuity again = stream(**tuner, 2'000);
    check(again.packets >= 2'000 && again.broken == 0, "packets again");
}

/// The frontend thread applies a tune, so what reaches the demodulator is awaited.
void selects_a_pipe()
{
    Stick stick;
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner.has_value(), "a tuner");
    if (!tuner) {
        return;
    }
    check((*tuner)->tune(channel).has_value() && locks(**tuner), "a DVB-T lock");
    // The driver reads tuner statistics on a timer, later.
    check(eventually([&] {
              const auto measures = (*tuner)->measures();
              return measures.cnr_mdb == 25'000 && measures.strength_mdbm == SimulatedTuner::strength * 1'000;
          }),
          "the ratio of the demodulator and the strength of the tuner");
    check(transport->asked_again(), "the transport to pass");
    check(stick.demodulator.pipe == SimulatedDemodulator::no_selection, "no pipe selection in DVB-T");
    const auto selects = [&](std::optional<std::uint8_t> plp, int expected) {
        const qvn::bridge::TuneRequest request{
            qvn::bridge::TerrestrialTune{.delivery = qvn::bridge::Delivery::dvbt2, .frequency_hz = 522'000'000, .bandwidth_hz = 8'000'000, .plp = plp}};
        check((*tuner)->tune(request).has_value(), "the tune");
        check(eventually([&] { return stick.demodulator.pipe == expected; }),
              "pipe " + std::to_string(expected) + " to reach the demodulator, got " + std::to_string(stick.demodulator.pipe.load()));
    };
    selects(std::nullopt, SimulatedDemodulator::automatic_pipe);
    selects(0, 0);
    selects(255, 255);
    // A tune naming no pipe keeps none from before.
    selects(std::nullopt, SimulatedDemodulator::automatic_pipe);
}

void says_what_it_is()
{
    Stick stick;
    const auto description = solohd_description();
    const auto transport = stick.plug(description);
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner.has_value(), "a tuner");
    if (!tuner) {
        return;
    }
    const qvn::bridge::Capabilities capabilities = (*tuner)->capabilities();
    check(capabilities.vendor_id == std::optional<std::uint16_t>(description.vendor) && capabilities.product_id == std::optional<std::uint16_t>(description.product),
          "the identifiers of the device");
    check(capabilities.driver.has_value() && !capabilities.driver->empty(), "the name of the driver that serves the device");
    check(capabilities.frequency_hz.has_value() && capabilities.frequency_hz->max > capabilities.frequency_hz->min, "the frequency limits of the frontend");
    check(capabilities.symbol_rate.has_value() && capabilities.symbol_rate->max > capabilities.symbol_rate->min, "the symbol rate limits of the frontend, which has cable");
    check(capabilities.multiple_plp.has_value() && capabilities.fec_auto.has_value(), "the two abilities, which the frontend always states");
}

void no_signal()
{
    Stick stick;
    stick.demodulator.locked = false;
    stick.bridge.no_signal = true;
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner && (*tuner)->tune(channel).has_value(), "the tune");
    if (!tuner) {
        return;
    }
    check(eventually([&] { return (*tuner)->signal() == Signal::none; }), "a demodulator that answers without a lock");
    check(transport->asked_again(), "the transport to pass");
    std::vector<std::uint8_t> buffer(188 * 348);
    // A status read may find it busy; await the answer.
    std::expected<Signal, TunerError> reception = Signal::locked;
    static_cast<void>(eventually([&] { return (reception = (*tuner)->signal()) == Signal::none; }));
    const auto data = (*tuner)->read(buffer);
    check(reception == Signal::none, std::string("still no signal, got ") + describe(reception));
    check(data && data->length == 0, data ? "no data, got " + std::to_string(data->length) + " bytes"
                                          : "a read that succeeds, got error " + std::to_string(static_cast<int>(data.error())));
    stick.demodulator.locked = true;
    stick.bridge.no_signal = false;
    check(locks(**tuner), "the lock when the signal arrives");
    check(stream(**tuner, 500).packets >= 500, "and its data");
}

void demodulator_without_firmware()
{
    Stick stick(false);
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner && (*tuner)->tune(channel).has_value(), "the tune to be accepted, since the driver starts the chip later");
    if (!tuner) {
        return;
    }
    std::this_thread::sleep_for(500ms);
    const auto signal = (*tuner)->signal();
    check(!signal && signal.error() == TunerError::not_ready, "a demodulator that did not start to be told from an empty channel");
}

void removed_while_streaming()
{
    Stick stick;
    auto transport = stick.plug();
    auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner && (*tuner)->tune(channel).has_value() && locks(**tuner), "a locked tuner");
    if (!tuner) {
        return;
    }
    check(stream(**tuner, 1'000).packets >= 1'000, "data");
    transport->unplug();
    std::vector<std::uint8_t> buffer(188 * 348);
    check(eventually([&] {
        const auto data = (*tuner)->read(buffer);
        const auto signal = (*tuner)->signal();
        return !data && data.error() == TunerError::removed && !signal && signal.error() == TunerError::removed;
    }), "reads and status to say the device is gone");
    const auto tuned = (*tuner)->tune(channel);
    check(!tuned && tuned.error() == TunerError::removed, "no tune on a removed device");
    (*tuner)->stop();
    tuner->reset();
    transport.reset();

    const auto returned = stick.plug();
    const auto second = KernelTuner::open(quiet, *returned);
    check(second.has_value(), "the device that came back to bind again");
    if (second) {
        check((*second)->tune(channel).has_value() && locks(**second), "and to lock");
        const Continuity again = stream(**second, 1'000);
        check(again.packets >= 1'000 && again.broken == 0, "and to stream");
    }
}

void removed_while_idle_and_released_while_streaming()
{
    Stick stick;
    {
        auto transport = stick.plug();
        const auto tuner = KernelTuner::open(quiet, *transport);
        check(tuner && (*tuner)->present(), "a tuner that is there");
        transport->unplug();
        transport->announce_removal();
        check(tuner && !(*tuner)->present(), "the notice of the system to be enough, with no transfer made");
        check(tuner && (*tuner)->deliveries().size() == 3, "what the tuner received to be remembered");
    }
    {
        auto transport = stick.plug();
        const auto tuner = KernelTuner::open(quiet, *transport);
        check(tuner.has_value(), "a tuner");
        transport->unplug();
        // Destroying the tuner of a vanished device must end.
    }
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner && (*tuner)->tune(channel).has_value() && locks(**tuner), "a locked tuner");
    check(tuner && stream(**tuner, 500).packets >= 500, "data, with the tuner destroyed in mid stream");
}

void isochronous_device()
{
    Stick stick;
    const auto transport = stick.plug(solohd_description(Streaming::isochronous));
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner && (*tuner)->tune(channel).has_value() && locks(**tuner), "a locked tuner");
    if (!tuner) {
        return;
    }
    check(transport->alternate_of(0) == 1, "the alternate setting that carries the isochronous endpoint");
    const Continuity continuity = stream(**tuner, 2'000);
    check(continuity.packets >= 2'000 && continuity.broken == 0, "packets in order over isochronous URBs");
}

void through_the_socket()
{
    Stick stick;
    const auto transport = stick.plug();
    const auto tuner = KernelTuner::open(quiet, *transport);
    check(tuner.has_value(), "a tuner");
    if (!tuner) {
        return;
    }
    const std::filesystem::path socket = "/tmp/qvnd-" + std::to_string(::getpid()) + ".sock";
    auto server = qvn::bridge::Server::listen(quiet, **tuner, {.socket = socket});
    check(server.has_value(), "a server");
    if (!server) {
        return;
    }
    const std::jthread serving([&](const std::stop_token& stop) { (*server)->run(stop); });

    qvn::testing::BridgeClient control(socket);
    control.send(json{{"protocol", 2}, {"role", "control"}});
    check(control.receive().value_or(json::object()).value("ok", false), "the control opening");
    qvn::testing::BridgeClient packets(socket);
    packets.send(json{{"protocol", 2}, {"role", "stream"}});
    check(packets.receive().value_or(json::object()).value("ok", false), "the stream opening");
    control.send(json{{"command", "tune"}, {"delivery_system", "DVBT"}, {"frequency_hz", 498'000'000}, {"bandwidth_hz", 8'000'000}});
    check(control.receive_until("state", "locked").has_value(), "a locked event");
    Continuity continuity;
    continuity.take(packets.read(188 * 5'000));
    check(continuity.packets >= 5'000 && continuity.broken == 0, "five thousand packets in order through the socket");
    transport->unplug();
    check(control.receive_until("state", "removed").has_value(), "the removal to reach the client");
    control.send(json{{"command", "info"}});
    check(control.receive_until("state", "removed").has_value(), "and the server to keep answering");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"binds_from_descriptors", binds_from_descriptors},
        {"refused_devices", refused_devices},
        {"tunes_locks_and_streams", tunes_locks_and_streams},
        {"selects_a_pipe", selects_a_pipe},
        {"says_what_it_is", says_what_it_is},
        {"no_signal", no_signal},
        {"demodulator_without_firmware", demodulator_without_firmware},
        {"removed_while_streaming", removed_while_streaming},
        {"removed_while_idle_and_released_while_streaming", removed_while_idle_and_released_while_streaming},
        {"isochronous_device", isochronous_device},
        {"through_the_socket", through_the_socket},
    });
}
