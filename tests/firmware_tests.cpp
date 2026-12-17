// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The firmware folder against names and files it must refuse. One case per argument.

#include "firmware/directory.hpp"
#include "support/captured_error.hpp"
#include "support/check.hpp"
#include "support/temporary_folder.hpp"

#include <qvnusbdvb/firmware.h>

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using qvn::FirmwareDirectory;
using qvn::FirmwareError;
using qvn::testing::captured_error;
using qvn::testing::check;

namespace {

/// Writes nothing below an error.
const qvn::Log quiet(qvn::LogLevel::error);

/// A folder removed with the case, holding a file one level up that must not be reachable.
class Folder final {
public:
    /// Makes the folders and the files the cases read.
    Folder()
    {
        std::filesystem::create_directories(firmware() / "inner");
        write("outside.fw", "secret");
        write("firmware/inner/nested.fw", "nested");
    }

    /// Writes a file.
    /// @param relative Its path under the root of the folder.
    /// @param content What it holds.
    void write(const std::string& relative, const std::string& content) const
    {
        std::ofstream(_root.path() / relative, std::ios::binary) << content;
    }

    /// @return The firmware folder.
    [[nodiscard]] std::filesystem::path firmware() const { return _root.path() / "firmware"; }

private:
    /// The folder that holds the firmware folder and a file outside it.
    qvn::testing::TemporaryFolder _root{std::filesystem::temp_directory_path() / "qvnusbdvb-loader"};
};

void reads_a_file()
{
    const Folder folder;
    folder.write("firmware/chip.fw", std::string("\x10\x00\x7f", 3));
    const FirmwareDirectory directory(quiet, folder.firmware());
    const auto content = directory.read("chip.fw");
    check(content && *content == std::vector<std::uint8_t>{0x10, 0x00, 0x7F}, "the bytes of the file, zero included");
    folder.write("firmware/largest.fw", "x");
    std::filesystem::resize_file(folder.firmware() / "largest.fw", FirmwareDirectory::largest_file);
    const auto largest = directory.read("largest.fw");
    check(largest && largest->size() == FirmwareDirectory::largest_file, "a file of the largest size to be read whole");
}

void refuses_names_that_leave_the_folder()
{
    const Folder folder;
    const FirmwareDirectory directory(quiet, folder.firmware());
    // Some drivers ask for a file of one folder.
    check(directory.read("inner/nested.fw").has_value(), "a file of one folder to be read");
    for (const std::string_view name : {"../outside.fw", "inner/../../outside.fw", "inner/../chip.fw", "/etc/hosts",
             "inner/deeper/nested.fw", "inner/", "/inner", "inner//nested.fw", "..", ".", ""}) {
        const auto content = directory.read(name);
        check(!content && content.error() == FirmwareError::unusable, std::string("'") + std::string(name) + "' to be refused");
    }
}

void refuses_unusable_files()
{
    const Folder folder;
    folder.write("firmware/empty.fw", "");
    folder.write("firmware/huge.fw", "x");
    // Sparse: the size is set without writing the bytes.
    std::filesystem::resize_file(folder.firmware() / "huge.fw", FirmwareDirectory::largest_file + 1);
    const FirmwareDirectory directory(quiet, folder.firmware());
    for (const std::string_view name : {"empty.fw", "huge.fw", "inner"}) {
        const auto content = directory.read(name);
        check(!content && content.error() == FirmwareError::unusable, std::string(name) + " to be refused");
    }
}

void absent_files_and_folders()
{
    const Folder folder;
    for (const FirmwareDirectory& directory : {FirmwareDirectory(quiet, folder.firmware()), FirmwareDirectory(quiet, std::nullopt),
                                               FirmwareDirectory(quiet, folder.firmware() / "nowhere")}) {
        const auto content = directory.read("chip.fw");
        check(!content && content.error() == FirmwareError::absent, "an absent file to be told from an unusable one");
    }
}

void the_loader_follows_the_log_level()
{
    const Folder folder;
    qvn_firmware_configure(folder.firmware().c_str());
    const auto read_absent = [] {
        std::uint8_t* data = nullptr;
        std::size_t size = 0;
        check(qvn_firmware_read("absent.fw", &data, &size) == QVN_FIRMWARE_ABSENT, "an absent file");
    };
    check(captured_error(read_absent).empty(), "an informational message to be silent at the default level");
    qvn::set_firmware_log_threshold(qvn::LogLevel::info);
    check(captured_error(read_absent).find("no firmware file absent.fw in the firmware folder") != std::string::npos, "a missing file to be named at info");
}

void the_log_names_a_file_and_never_its_folder()
{
    const Folder folder;
    folder.write("firmware/chip.fw", "x");
    folder.write("firmware/empty.fw", "");
    qvn_firmware_configure(folder.firmware().c_str());
    qvn::set_firmware_log_threshold(qvn::LogLevel::debug);
    const auto read_three = [] {
        std::uint8_t* data = nullptr;
        std::size_t size = 0;
        check(qvn_firmware_read("absent.fw", &data, &size) == QVN_FIRMWARE_ABSENT, "an absent file");
        check(qvn_firmware_read("empty.fw", &data, &size) == QVN_FIRMWARE_UNUSABLE, "an empty file");
        check(qvn_firmware_read("chip.fw", &data, &size) == QVN_FIRMWARE_OK, "a usable file");
        std::free(data);
    };
    const std::string written = captured_error(read_three);
    check(written.find("absent.fw") != std::string::npos && written.find("empty.fw") != std::string::npos && written.find("chip.fw") != std::string::npos,
        "each file to be named");
    check(written.find(folder.firmware().string()) == std::string::npos && written.find("qvnusbdvb-loader") == std::string::npos,
        "the folder of the person to stay out of the log");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"reads_a_file", reads_a_file},
        {"refuses_names_that_leave_the_folder", refuses_names_that_leave_the_folder},
        {"refuses_unusable_files", refuses_unusable_files},
        {"absent_files_and_folders", absent_files_and_folders},
        {"the_loader_follows_the_log_level", the_loader_follows_the_log_level},
        {"the_log_names_a_file_and_never_its_folder", the_log_names_a_file_and_never_its_folder},
    });
}
