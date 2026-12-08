// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The firmware folder against names and files it must refuse. One case per argument.

#include "support/check.hpp"

#include "firmware/directory.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

using qvn::FirmwareDirectory;
using qvn::FirmwareError;
using qvn::testing::check;

namespace {

const qvn::Log quiet(qvn::LogLevel::error);

/// A folder removed with the case, holding a file one level up that must not be reachable.
class Folder final {
public:
    Folder() : _root(std::filesystem::temp_directory_path() / ("qvnusbdvb-loader-" + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(_root / "firmware" / "inner");
        write("outside.fw", "secret");
        write("firmware/inner/nested.fw", "nested");
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
    ~Folder() { std::filesystem::remove_all(_root); }

    void write(const std::string& relative, const std::string& content) const
    {
        std::ofstream(_root / relative, std::ios::binary) << content;
    }

    [[nodiscard]] std::filesystem::path firmware() const { return _root / "firmware"; }

private:
    std::filesystem::path _root;
};

void reads_a_file()
{
    const Folder folder;
    folder.write("firmware/chip.fw", std::string("\x10\x00\x7f", 3));
    const FirmwareDirectory directory(quiet, folder.firmware());
    const auto content = directory.read("chip.fw");
    check(content && *content == std::vector<std::uint8_t>{0x10, 0x00, 0x7F}, "the bytes of the file, zero included");
}

void refuses_names_with_folders()
{
    const Folder folder;
    const FirmwareDirectory directory(quiet, folder.firmware());
    for (const std::string_view name : {"../outside.fw", "inner/nested.fw", "/etc/hosts", "..", ".", ""}) {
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

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"reads_a_file", reads_a_file},
        {"refuses_names_with_folders", refuses_names_with_folders},
        {"refuses_unusable_files", refuses_unusable_files},
        {"absent_files_and_folders", absent_files_and_folders},
    });
}
