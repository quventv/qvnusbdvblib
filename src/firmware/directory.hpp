// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A folder of firmware files supplied by the user.

#pragma once

#include "../log.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace qvn {

/// Why a firmware file was not read.
enum class FirmwareError {
    /// There is no such file, or no folder was named.
    absent,
    /// The name or the file cannot be used.
    unusable,
};

/// Reads firmware files from one folder.
class FirmwareDirectory final {
public:
    /// The largest file read, past the largest firmware of the hosted drivers.
    static constexpr std::uintmax_t largest_file = 4U * 1024U * 1024U;

    /// @param log Where refusals are written. It must outlive the folder.
    /// @param path The folder, or nothing when the user named none.
    FirmwareDirectory(const Log& log, std::optional<std::filesystem::path> path);

    /// @param name A file name, or a folder of the firmware folder and a file in it.
    /// @return The content of the file, or why it was not read.
    [[nodiscard]] std::expected<std::vector<std::uint8_t>, FirmwareError> read(std::string_view name) const;

private:
    /// Where refusals are written.
    const Log* _log;
    /// The folder, or nothing when the user named none.
    std::optional<std::filesystem::path> _path;
};

/// Sets the lowest level written by the loader the drivers call, which carries no log of its own.
/// @param threshold The level.
void set_firmware_log_threshold(LogLevel threshold);

}  // namespace qvn
