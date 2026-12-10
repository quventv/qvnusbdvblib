// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The delivery systems the bridge tunes, written once.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

namespace qvn::bridge {

/// The delivery system to tune in.
enum class Delivery : std::uint8_t { dvbt, dvbt2, dvbc };

/// The last enumerator of `Delivery`; the table has one row for each enumerator up to it.
inline constexpr Delivery last_delivery = Delivery::dvbc;

/// What a carrier of a system is told by.
enum class TuneShape : std::uint8_t {
    /// A channel width and, where the system has them, a pipe.
    terrestrial,
    /// A symbol rate.
    cable,
};

/// What the protocol knows of one delivery system.
struct DeliveryRow {
    /// The system.
    Delivery delivery;
    /// The name the protocol writes it as.
    std::string_view name;
    /// The first version of the protocol that knows it.
    int first_protocol;
    /// How a carrier of it is told.
    TuneShape shape;
    /// Whether a carrier of it may name a physical layer pipe.
    bool pipes;
};

/// Holds the row of each delivery system, from which the names, the versions that know them and the shape of a tune are read.
class DeliveryTable final {
public:
    /// @param delivery A system.
    /// @return Its row; every enumerator has one, which the tests prove.
    [[nodiscard]] constexpr const DeliveryRow& of(Delivery delivery) const noexcept
    {
        for (const DeliveryRow& row : rows_) {
            if (row.delivery == delivery) {
                return row;
            }
        }
        std::unreachable();
    }

    /// @param name A name as the protocol writes it.
    /// @return The row of the system of that name, or nothing for a name no system has.
    [[nodiscard]] constexpr const DeliveryRow* named(std::string_view name) const noexcept
    {
        for (const DeliveryRow& row : rows_) {
            if (row.name == name) {
                return &row;
            }
        }
        return nullptr;
    }

    /// @return Every row, in the order of the enumerators.
    [[nodiscard]] constexpr std::span<const DeliveryRow> rows() const noexcept { return rows_; }

private:
    static constexpr auto rows_ = std::to_array<DeliveryRow>({
        {.delivery = Delivery::dvbt, .name = "DVBT", .first_protocol = 2, .shape = TuneShape::terrestrial, .pipes = false},
        {.delivery = Delivery::dvbt2, .name = "DVBT2", .first_protocol = 2, .shape = TuneShape::terrestrial, .pipes = true},
        {.delivery = Delivery::dvbc, .name = "DVBC", .first_protocol = 3, .shape = TuneShape::cable, .pipes = false},
    });
    static_assert(rows_.size() == static_cast<std::size_t>(last_delivery) + 1, "a row for each system");
};

}  // namespace qvn::bridge