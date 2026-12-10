// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The role of a tuner the bridge serves.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace qvn::bridge {

/// The delivery system to tune in.
enum class Delivery { dvbt, dvbt2, dvbc };

/// What to tune.
struct TuneRequest {
    Delivery delivery = Delivery::dvbt;
    std::uint32_t frequency_hz = 0;
    /// The channel bandwidth of a terrestrial multiplex; zero for cable.
    std::uint32_t bandwidth_hz = 0;
    /// The symbol rate in bauds of a cable carrier; zero otherwise.
    std::uint32_t symbol_rate = 0;
    /// The physical layer pipe of a DVB-T2 multiplex; absent leaves the choice to the demodulator.
    std::optional<std::uint8_t> plp = std::nullopt;
};

/// What the demodulator receives.
enum class Signal { none, carrier, locked };

/// What the driver measures of the signal, each only where it states it.
struct Measures {
    /// The strength in thousandths of a dBm.
    std::optional<std::int64_t> strength_mdbm = std::nullopt;
    /// The carrier to noise ratio in thousandths of a dB.
    std::optional<std::int64_t> cnr_mdb = std::nullopt;
    /// The share of the blocks received since the previous call that had no error left, from 0 to 100.
    std::optional<std::uint8_t> quality_percent = std::nullopt;
};

/// What a tuner says of itself, before any tuning.
struct Capabilities {
    /// The USB identifiers of the device, where it has them.
    std::optional<std::uint16_t> vendor_id = std::nullopt;
    std::optional<std::uint16_t> product_id = std::nullopt;
    /// The name of the driver that serves the device; empty where none is named.
    std::string driver;
    /// The lowest and highest centre frequency in hertz; the highest is zero where the driver gives none.
    std::uint32_t frequency_min_hz = 0;
    std::uint32_t frequency_max_hz = 0;
    /// The lowest and highest symbol rate in bauds; the highest is zero where the driver gives none.
    std::uint32_t symbol_rate_min = 0;
    std::uint32_t symbol_rate_max = 0;
    /// Whether the frontend selects among the pipes of a multiple-stream carrier.
    bool multiple_stream = false;
    /// Whether the frontend detects the error correction itself.
    bool fec_auto = false;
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
