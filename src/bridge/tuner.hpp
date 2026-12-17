// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The role of a tuner the bridge serves.

#pragma once

#include "delivery.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace qvn::bridge {

/// The size in bytes of an MPEG transport packet.
inline constexpr std::size_t transport_packet_size = 188;

/// A terrestrial carrier: a channel width and, for DVB-T2, a pipe.
struct TerrestrialTune {
    /// DVB-T or DVB-T2.
    Delivery delivery = Delivery::dvbt;
    /// The centre frequency in hertz.
    std::uint32_t frequency_hz = 0;
    /// The channel bandwidth.
    std::uint32_t bandwidth_hz = 0;
    /// The physical layer pipe of a DVB-T2 multiplex; absent leaves the choice to the demodulator.
    std::optional<std::uint8_t> plp = std::nullopt;
};

/// A cable carrier: a symbol rate, the modulation and the error correction being the demodulator's to detect.
struct CableTune {
    /// The centre frequency in hertz.
    std::uint32_t frequency_hz = 0;
    /// The symbol rate in bauds.
    std::uint32_t symbol_rate = 0;
};

/// What to tune: one of the forms, so that a width on a cable carrier or a rate on a terrestrial one cannot be made.
class TuneRequest final {
public:
    /// @param form A terrestrial carrier.
    TuneRequest(const TerrestrialTune& form) : form_(form) {}

    /// @param form A cable carrier.
    TuneRequest(const CableTune& form) : form_(form) {}

    /// @return The system the carrier belongs to.
    [[nodiscard]] Delivery delivery() const noexcept { return std::visit(DeliveryOf{}, form_); }

    /// @return The centre frequency in hertz.
    [[nodiscard]] std::uint32_t frequency_hz() const noexcept
    {
        return std::visit([](const auto& form) noexcept { return form.frequency_hz; }, form_);
    }

    /// @return The terrestrial form, or null for a cable carrier.
    [[nodiscard]] const TerrestrialTune* terrestrial() const noexcept { return std::get_if<TerrestrialTune>(&form_); }

    /// @return The cable form, or null for a terrestrial carrier.
    [[nodiscard]] const CableTune* cable() const noexcept { return std::get_if<CableTune>(&form_); }

private:
    /// Reads the system a form belongs to.
    struct DeliveryOf {
        /// @param form A terrestrial form.
        /// @return Its system.
        [[nodiscard]] Delivery operator()(const TerrestrialTune& form) const noexcept { return form.delivery; }
        /// @return The system of a cable form.
        [[nodiscard]] Delivery operator()(const CableTune&) const noexcept { return Delivery::dvbc; }
    };

    /// The form the request takes.
    std::variant<TerrestrialTune, CableTune> form_;
};

/// What the demodulator receives.
enum class Signal {
    /// Nothing is received.
    none,
    /// A carrier is seen, but the demodulator has not locked.
    carrier,
    /// The demodulator has locked.
    locked,
};

/// What the driver measures of the signal, each only where it states it.
struct Measures {
    /// The strength in thousandths of a dBm.
    std::optional<std::int64_t> strength_mdbm = std::nullopt;
    /// The carrier to noise ratio in thousandths of a dB.
    std::optional<std::int64_t> cnr_mdb = std::nullopt;
    /// The share of the blocks received since the previous call that had no error left, from 0 to 100.
    std::optional<std::uint8_t> quality_percent = std::nullopt;
};

/// An inclusive range of a quantity, the lower end not above the higher.
struct Range {
    /// The lower end.
    std::uint32_t min = 0;
    /// The higher end.
    std::uint32_t max = 0;
};

/// What a tuner says of itself, before any tuning; each field is nothing where the tuner does not know it.
struct Capabilities {
    /// The USB vendor identifier of the device.
    std::optional<std::uint16_t> vendor_id = std::nullopt;
    /// The USB product identifier of the device.
    std::optional<std::uint16_t> product_id = std::nullopt;
    /// The bus the device is on; nothing where the system does not say.
    std::optional<std::uint8_t> bus = std::nullopt;
    /// The ports from the root hub to the device; empty where the system does not say.
    std::vector<std::uint8_t> port_path = {};
    /// The serial number string of the device.
    std::optional<std::string> serial = std::nullopt;
    /// The name of the driver that serves the device.
    std::optional<std::string> driver = std::nullopt;
    /// The centre frequencies the frontend covers, in hertz.
    std::optional<Range> frequency_hz = std::nullopt;
    /// The symbol rates the frontend covers, in bauds.
    std::optional<Range> symbol_rate = std::nullopt;
    /// Whether the frontend selects among the pipes of a multiple-stream carrier.
    std::optional<bool> multiple_plp = std::nullopt;
    /// Whether the frontend detects the error correction itself.
    std::optional<bool> fec_auto = std::nullopt;
};

/// Why a tuner could not do what was asked.
enum class TunerError {
    /// The demodulator has not started, so there is nothing to report yet.
    not_ready,
    /// The device is gone, for good.
    removed,
    /// The driver refused or failed.
    failed,
};

/// What a read delivered.
struct TunerData {
    /// The bytes written to the buffer, possibly zero.
    std::size_t length = 0;
    /// Whether data was dropped before this read because reading was too slow.
    bool overflowed = false;
};

/// One tuner. Called from one thread; no call waits for reception.
class Tuner {
public:
    /// Makes a tuner.
    Tuner() = default;
    Tuner(const Tuner&) = delete;
    Tuner& operator=(const Tuner&) = delete;
    virtual ~Tuner() = default;

    /// @return The name of the tuner as its driver gives it.
    [[nodiscard]] virtual std::string name() const = 0;

    /// @return The delivery systems the tuner receives.
    [[nodiscard]] virtual std::vector<Delivery> deliveries() const = 0;

    /// @return What the tuner says of itself.
    [[nodiscard]] virtual Capabilities capabilities() const = 0;

    /// @return False once the device is gone, noticed with no call on the tuner.
    [[nodiscard]] virtual bool present() = 0;

    /// Tunes and starts passing the whole multiplex to read().
    /// @param request What to tune, already validated.
    /// @return Nothing, or why the request was not accepted.
    [[nodiscard]] virtual std::expected<void, TunerError> tune(const TuneRequest& request) = 0;

    /// @return What is received, or why that cannot be told.
    [[nodiscard]] virtual std::expected<Signal, TunerError> signal() = 0;

    /// @return The measures of the signal being received; empty where the driver states none.
    [[nodiscard]] virtual Measures measures() = 0;

    /// @param buffer Receives transport packets.
    /// @return What was read, or why reading failed.
    [[nodiscard]] virtual std::expected<TunerData, TunerError> read(std::span<std::uint8_t> buffer) = 0;

    /// Stops the stream.
    virtual void stop() = 0;
};

}  // namespace qvn::bridge
