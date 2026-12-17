// SPDX-License-Identifier: GPL-2.0-only
#include "directory.hpp"

#include <qvnusbdvb/firmware.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <system_error>
#include <utility>

namespace {

/// @param part A name.
/// @return Whether a name is one folder entry: not empty, not a dot entry, and no separator.
bool plain(std::string_view part)
{
    return !part.empty() && part != "." && part != ".." && part.find('/') == std::string_view::npos;
}

/// @param name A name a driver asks for.
/// @return Whether a name stays inside the firmware folder: a file there, or a file of one folder in it.
bool names_a_file_inside(std::string_view name)
{
    const auto slash = name.find('/');
    return slash == std::string_view::npos ? plain(name) : plain(name.substr(0, slash)) && plain(name.substr(slash + 1));
}

}  // namespace

namespace qvn {

FirmwareDirectory::FirmwareDirectory(const Log& log, std::optional<std::filesystem::path> path) :
    _log(&log),
    _path(std::move(path))
{
}

std::expected<std::vector<std::uint8_t>, FirmwareError> FirmwareDirectory::read(std::string_view name) const
{
    if (!names_a_file_inside(name)) {
        _log->write(LogLevel::error, "'{}' is not a firmware file name", name);
        return std::unexpected(FirmwareError::unusable);
    }
    if (!_path) {
        _log->write(LogLevel::warn, "firmware '{}' is needed and no firmware folder was given", name);
        return std::unexpected(FirmwareError::absent);
    }
    const std::filesystem::path file = *_path / name;
    std::error_code failure;
    const std::filesystem::file_status status = std::filesystem::status(file, failure);
    if (status.type() == std::filesystem::file_type::not_found) {
        _log->write(LogLevel::info, "no firmware file {} in the firmware folder", name);
        return std::unexpected(FirmwareError::absent);
    }
    if (failure) {
        _log->write(LogLevel::error, "{} cannot be examined: {}", name, failure.message());
        return std::unexpected(FirmwareError::unusable);
    }
    const std::uintmax_t size = std::filesystem::is_regular_file(status) ? std::filesystem::file_size(file, failure) : 0;
    if (failure || size == 0 || size > largest_file) {
        _log->write(LogLevel::error, "{} is not a usable firmware file", name);
        return std::unexpected(FirmwareError::unusable);
    }
    std::vector<std::uint8_t> content(static_cast<std::size_t>(size));
    std::ifstream stream(file, std::ios::binary);
    stream.read(reinterpret_cast<char*>(content.data()), static_cast<std::streamsize>(content.size()));
    if (!stream || std::cmp_not_equal(stream.gcount(), content.size())) {
        _log->write(LogLevel::error, "{} cannot be read whole", name);
        return std::unexpected(FirmwareError::unusable);
    }
    _log->write(LogLevel::info, "read {} byte(s) of firmware {}", content.size(), name);
    return content;
}

}  // namespace qvn

namespace {

/// Where the loader the drivers call writes; never destroyed, as driver threads may read firmware during exit.
qvn::Log& firmware_log = *new qvn::Log(qvn::LogLevel::warn);
/// Guards the log and the folder.
std::mutex& firmware_lock = *new std::mutex;
/// The folder of the process; the kernel interface has no context, so there is one.
qvn::FirmwareDirectory& firmware_directory = *new qvn::FirmwareDirectory(firmware_log, std::nullopt);

}  // namespace

void qvn::set_firmware_log_threshold(LogLevel threshold)
{
    const std::lock_guard lock(firmware_lock);
    firmware_log = Log(threshold);
}

extern "C" {

void qvn_firmware_configure(const char* directory)
{
    const std::lock_guard lock(firmware_lock);
    firmware_directory = qvn::FirmwareDirectory(
        firmware_log, directory == nullptr ? std::nullopt : std::optional<std::filesystem::path>(directory));
}

qvn_firmware_result qvn_firmware_read(const char* name, std::uint8_t** data, std::size_t* size)
{
    const std::lock_guard lock(firmware_lock);
    const auto content = firmware_directory.read(name);
    if (!content) {
        return content.error() == qvn::FirmwareError::absent ? QVN_FIRMWARE_ABSENT : QVN_FIRMWARE_UNUSABLE;
    }
    auto* copy = static_cast<std::uint8_t*>(std::malloc(content->size()));
    if (copy == nullptr) {
        firmware_log.write(qvn::LogLevel::error, "no memory to hand over firmware {}", name);
        return QVN_FIRMWARE_UNUSABLE;
    }
    std::ranges::copy(*content, copy);
    *data = copy;
    *size = content->size();
    return QVN_FIRMWARE_OK;
}

}
