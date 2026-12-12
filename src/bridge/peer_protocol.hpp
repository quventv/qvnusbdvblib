// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The version of the protocol a client speaks, and what that version knows.

#pragma once

#include "delivery.hpp"

#include <cstdint>

namespace qvn::bridge {

/// The version of the protocol a client opened with; the replies and events it is sent are those of that version.
class PeerProtocol final {
public:
    /// The oldest version the server still speaks.
    static constexpr int oldest = 2;
    /// The newest version the server speaks.
    static constexpr int newest = 3;
    /// The first version whose replies describe the tuner and the reception beyond the state.
    static constexpr int first_detailed = 3;

    /// @param version A version offered by a client.
    /// @return Whether the server speaks it.
    [[nodiscard]] static constexpr bool speaks(std::int64_t version) noexcept { return version >= oldest && version <= newest; }

    /// @param version A version the server speaks.
    explicit constexpr PeerProtocol(int version) noexcept : version_(version) {}

    /// @return The number of the version.
    [[nodiscard]] constexpr int version() const noexcept { return version_; }

    /// @param row A delivery system.
    /// @return Whether this version knows of it.
    [[nodiscard]] constexpr bool knows(const DeliveryRow& row) const noexcept { return version_ >= row.first_protocol; }

    /// @return Whether this version tells the capabilities of the tuner in the reply to `info`.
    [[nodiscard]] constexpr bool has_capabilities() const noexcept { return version_ >= first_detailed; }

    /// @return Whether this version tells the quality of reception in the reply to `status`.
    [[nodiscard]] constexpr bool has_quality() const noexcept { return version_ >= first_detailed; }

    /// @return Whether this version tells in the reply to `status` whether the demodulator sees a carrier.
    [[nodiscard]] constexpr bool has_carrier() const noexcept { return version_ >= first_detailed; }

private:
    int version_;
};

}  // namespace qvn::bridge