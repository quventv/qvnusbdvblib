// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A simulated EM28178 bridge, the descriptors of a WinTV-soloHD and a folder of firmware for it.

#pragma once

#include "support/chips.hpp"
#include "support/simulated_transport.hpp"
#include "support/temporary_folder.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace qvn::testing {

/// The endpoint the stream arrives on.
inline constexpr std::uint8_t stream_endpoint = 0x84;
/// The packet identifier of the stream.
inline constexpr std::uint16_t stream_pid = 0x0100;
/// The name of the firmware file of the demodulator.
inline constexpr std::string_view demodulator_firmware = "dvb-demod-si2168-b40-01.fw";

/// How the device streams.
enum class Streaming {
    /// The stream arrives on a bulk endpoint.
    bulk,
    /// The stream arrives on an isochronous endpoint of the second setting.
    isochronous,
};


/// The descriptors of a 2040:8268. The identifiers, the speed, the single interface and the bulk endpoint
/// 0x84 are those a public Linux log of the device reports and em28xx reads; the rest is filled in, and no
/// dump of a real device stands behind it. The isochronous shape belongs to other boards.
/// @param streaming How the device streams.
/// @return The descriptors.
inline qvn_usb_description solohd_description(Streaming streaming = Streaming::bulk)
{
    qvn_usb_description description{};
    description.vendor = 0x2040;
    description.product = 0x8268;
    description.release = 0x0100;
    description.speed = QVN_USB_SPEED_HIGH;
    std::strncpy(description.manufacturer, "HCW", sizeof(description.manufacturer) - 1);
    std::strncpy(description.product_name, "soloHD", sizeof(description.product_name) - 1);
    description.alternate_count = 1;
    description.alternates[0].interface_class = 0xFF;
    if (streaming == Streaming::bulk) {
        description.alternates[0].endpoint_count = 1;
        description.alternates[0].endpoints[0] = {stream_endpoint, 0x02, 512, 0};
    }
    else {
        description.alternate_count = 2;
        description.alternates[1] = description.alternates[0];
        description.alternates[1].alternate = 1;
        description.alternates[1].endpoint_count = 1;
        description.alternates[1].endpoints[0] = {stream_endpoint, 0x01, 940, 1};
    }
    return description;
}

/// The vendor protocol of the bridge: registers, I2C messages and a transport stream whose packets carry
/// a running number.
class Em28178 final : public Peripheral {
public:
    /// Whether the bridge answers nothing to a control request.
    std::atomic<bool> silent = false;
    /// How many bytes short a control read answers.
    std::atomic<std::uint32_t> shortfall = 0;
    /// Whether the stream is silent.
    std::atomic<bool> no_signal = false;
    /// The time between two buffers of stream, about 4 MB/s for the buffers em28xx asks for.
    std::chrono::microseconds pace{12'000};

    /// Makes a bridge whose registers hold the identity of the chip.
    Em28178()
    {
        // Register 0x0A identifies the chip.
        _registers[0x0A] = 114;
    }

    /// @param address A 7-bit I2C address on the second bus, where the board has its chips.
    /// @param chip The chip there, which must outlive the bridge.
    void place(std::uint16_t address, Chip& chip) { _chips.emplace(address, &chip); }

    /// @inheritdoc
    std::optional<Answer> answer(const qvn_usb_request& request) override
    {
        if (request.type == QVN_USB_CONTROL) {
            return control(request);
        }
        const bool enabled = (_registers[0x5F] & 0x01) != 0;
        const auto now = std::chrono::steady_clock::now();
        if (request.endpoint != stream_endpoint || !enabled || no_signal || now < _next_data) {
            return std::nullopt;
        }
        _next_data = now + pace;
        if (request.type == QVN_USB_BULK) {
            fill(std::span(request.buffer, request.length));
            return Answer{QVN_USB_OK, request.length};
        }
        std::uint32_t total = 0;
        for (std::uint32_t index = 0; index < request.packet_count; ++index) {
            qvn_usb_iso_packet& packet = request.packets[index];
            fill(std::span(request.buffer + packet.offset, packet.length));
            packet.actual_length = packet.length;
            packet.status = QVN_USB_OK;
            total += packet.length;
        }
        return Answer{QVN_USB_OK, total};
    }

private:
    /// Answers a control request of the vendor protocol.
    /// @param request The request.
    /// @return The answer, or nothing while the bridge is silent.
    std::optional<Answer> control(const qvn_usb_request& request)
    {
        if (silent) {
            return std::nullopt;
        }
        const bool to_host = (request.setup[0] & 0x80) != 0;
        const std::uint8_t vendor_request = request.setup[1];
        const std::uint16_t index = static_cast<std::uint16_t>(request.setup[4] | (request.setup[5] << 8));
        const std::span data(request.buffer, request.length);
        if (vendor_request == 0) {
            for (std::size_t offset = 0; offset < data.size(); ++offset) {
                std::uint8_t& reg = _registers[(index + offset) & 0xFF];
                if (to_host) {
                    data[offset] = reg;
                }
                else {
                    reg = data[offset];
                }
            }
        }
        else if (vendor_request == 2 || vendor_request == 3) {
            i2c(static_cast<std::uint16_t>(index >> 1), to_host, data);
        }
        else {
            return Answer{QVN_USB_STALLED, 0};
        }
        return Answer{QVN_USB_OK, request.length - std::min(request.length, shortfall.load())};
    }

    /// Carries an I2C message to the chip at an address.
    /// @param address The 7-bit address.
    /// @param to_host Whether the message reads.
    /// @param data The bytes of the message.
    void i2c(std::uint16_t address, bool to_host, std::span<std::uint8_t> data)
    {
        // Bit 2 of register 6 selects the second bus.
        const bool second_bus = (_registers[0x06] & 0x04) != 0;
        const auto chip = second_bus ? _chips.find(address) : _chips.end();
        // Register 5 holds the outcome; 0x10 means not acknowledged.
        _registers[0x05] = chip == _chips.end() ? 0x10 : 0x00;
        if (to_host) {
            std::ranges::fill(data, std::uint8_t{0});
        }
        if (chip != _chips.end() && !data.empty()) {
            if (to_host) {
                ++chip->second->reads;
                chip->second->answer(data);
            }
            else {
                chip->second->receive(data);
            }
        }
    }

    /// Fills a buffer with numbered transport packets.
    /// @param buffer The buffer.
    void fill(std::span<std::uint8_t> buffer)
    {
        for (std::size_t offset = 0; offset + 188 <= buffer.size(); offset += 188, ++_packet) {
            const std::span packet = buffer.subspan(offset, 188);
            std::ranges::fill(packet, std::uint8_t{0xAA});
            packet[0] = 0x47;
            packet[1] = static_cast<std::uint8_t>(stream_pid >> 8);
            packet[2] = static_cast<std::uint8_t>(stream_pid & 0xFF);
            packet[3] = static_cast<std::uint8_t>(0x10 | (_packet & 0x0F));
            for (int byte = 0; byte < 4; ++byte) {
                packet[static_cast<std::size_t>(4 + byte)] = static_cast<std::uint8_t>(_packet >> (24 - 8 * byte));
            }
        }
    }

    /// The registers of the bridge.
    std::array<std::uint8_t, 256> _registers{};
    /// The chips on the second bus, by address.
    std::map<std::uint16_t, Chip*> _chips;
    /// When the next buffer of stream is due.
    std::chrono::steady_clock::time_point _next_data{};
    /// The number of the next packet.
    std::uint32_t _packet = 0;
};

/// A folder of firmware, removed with the case.
class FirmwareFolder final {
public:
    /// @return The folder.
    [[nodiscard]] const std::filesystem::path& path() const { return _folder.path(); }

    /// Writes the firmware file of the demodulator.
    /// @param content The image.
    void write(std::span<const std::uint8_t> content) const
    {
        std::ofstream(path() / demodulator_firmware, std::ios::binary)
            .write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size()));
    }

private:
    /// The folder, removed with the object.
    TemporaryFolder _folder{std::filesystem::temp_directory_path() / "qvnusbdvb-firmware"};
};

}  // namespace qvn::testing
