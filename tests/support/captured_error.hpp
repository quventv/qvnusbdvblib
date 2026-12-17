// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// What a piece of code writes to standard error.

#pragma once

#include "temporary_folder.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>

namespace qvn::testing {

/// Runs something with standard error kept aside.
/// @param action What to run.
/// @return What it wrote there, or nothing when standard error could not be kept aside.
[[nodiscard]] inline std::string captured_error(const std::function<void()>& action)
{
    const TemporaryFolder folder(std::filesystem::temp_directory_path() / "qvnusbdvb-error");
    const std::filesystem::path capture = folder.path() / "stderr.txt";
    std::fflush(stderr);
    const int kept = ::dup(STDERR_FILENO);
    const int file = ::open(capture.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (kept < 0 || file < 0 || ::dup2(file, STDERR_FILENO) < 0) {
        return {};
    }
    // Restores standard error however the action ends.
    struct Restore {
        /// The descriptor that holds the standard error that was.
        int kept;
        /// The file the standard error is aside to.
        int file;
        /// Puts the standard error back.
        ~Restore()
        {
            std::fflush(stderr);
            ::dup2(kept, STDERR_FILENO);
            ::close(file);
            ::close(kept);
        }
    };
    {
        const Restore restore{kept, file};
        action();
    }
    std::ifstream written(capture);
    return std::string(std::istreambuf_iterator<char>(written), std::istreambuf_iterator<char>());
}

}  // namespace qvn::testing
