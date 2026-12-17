// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A folder that lasts as long as a case.

#pragma once

#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <string>

namespace qvn::testing {

/// A folder of this process, removed with everything in it when the object goes.
class TemporaryFolder final {
public:
    /// @param stem Where to make it; the process number and a count are appended, so that cases run side by side and
    /// one case may hold several.
    explicit TemporaryFolder(const std::filesystem::path& stem)
        : _path(stem.string() + "-" + std::to_string(::getpid()) + "-" + std::to_string(_made.fetch_add(1)))
    {
        std::filesystem::create_directory(_path);
    }
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;
    ~TemporaryFolder() { std::filesystem::remove_all(_path); }

    /// @return The folder.
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return _path; }

private:
    /// How many folders this process has made.
    inline static std::atomic<unsigned> _made{0};
    /// The folder.
    std::filesystem::path _path;
};

}  // namespace qvn::testing
