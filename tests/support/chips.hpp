// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Scripted Silicon Labs chips: what they answer on I2C. They say nothing about the real parts.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

namespace qvn::testing {

/// A device answering on a scripted bus.
class Chip {
public:
    Chip() = default;
    Chip(const Chip&) = delete;
    Chip& operator=(const Chip&) = delete;
    virtual ~Chip() = default;

    /// Takes a write message.
    /// @param data The bytes the driver sent.
    virtual void receive(std::span<const std::uint8_t> data) = 0;

    /// Fills a read message.
    /// @param data The bytes the driver asked for, zeroed.
    virtual void answer(std::span<std::uint8_t> data) = 0;

    /// The number of read messages answered.
    int reads = 0;
};

/// Acknowledges everything and never says it is clear to send.
class SilentChip final : public Chip {
public:
    void receive(std::span<const std::uint8_t>) override {}
    void answer(std::span<std::uint8_t>) override {}
};

/// Reports the error bit of the Silicon Labs command protocol.
class FailingChip final : public Chip {
public:
    void receive(std::span<const std::uint8_t>) override {}
    void answer(std::span<std::uint8_t> data) override { data[0] = 0xC0; }
};

/// A part revision as the revision query returns it.
using Revision = std::array<std::uint8_t, 4>;

inline constexpr Revision si2168_b40{'B', 68, '4', '0'};
inline constexpr Revision no_such_part{'Z', 99, '9', '9'};
inline constexpr std::uint16_t demodulator_address = 0x64;
inline constexpr std::uint16_t tuner_address = 0x60;

/// Is clear to send and reports a part revision to a long enough read.
class ReadyChip final : public Chip {
public:
    explicit ReadyChip(Revision revision) : _revision(revision) {}

    void receive(std::span<const std::uint8_t>) override {}

    void answer(std::span<std::uint8_t> data) override
    {
        data[0] = 0x80;
        if (data.size() > _revision.size()) {
            std::ranges::copy(_revision, data.begin() + 1);
        }
    }

private:
    Revision _revision;
};

/// @return The CRC-32 of the bytes, continuing from an earlier result.
inline std::uint32_t crc32(std::span<const std::uint8_t> data, std::uint32_t crc = 0)
{
    crc = ~crc;
    for (const std::uint8_t byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

/// A si2168 B40: takes a firmware download and refuses to boot an image whose CRC is not the expected
/// one, then reports the lock it is told to report. How the real chip reacts to a damaged image is not
/// known.
class SimulatedDemodulator final : public Chip {
public:
    /// @param expected_crc The CRC of the command bytes of a sound image.
    explicit SimulatedDemodulator(std::uint32_t expected_crc) : _expected(expected_crc) {}

    void receive(std::span<const std::uint8_t> data) override
    {
        constexpr std::array<std::uint8_t, 3> power_up{0xC0, 0x06, 0x01};
        constexpr std::array<std::uint8_t, 2> boot{0x01, 0x01};
        _command = data.empty() ? 0 : data.front();
        if (data.size() >= power_up.size() && std::ranges::equal(data.first(power_up.size()), power_up)) {
            _downloading = true;
            _crc = 0;
            _refused = false;
        }
        else if (std::ranges::equal(data, boot)) {
            _refused = _downloading && _crc != _expected;
            booted = _downloading && !_refused;
            _downloading = false;
        }
        else if (_downloading) {
            _crc = crc32(data, _crc);
        }
        else if (data.size() == 3 && data[0] == 0x52) {
            // The pipe selection: its number, then whether the chip is to use it.
            pipe = data[2] != 0 ? int{data[1]} : automatic_pipe;
        }
    }

    void answer(std::span<std::uint8_t> data) override
    {
        data[0] = _refused ? 0xC0 : 0x80;
        // 0xA0 asks the DVB-T status and 0x50 the DVB-T2 one; byte two holds the lock.
        if ((_command == 0xA0 || _command == 0x50) && data.size() > 2) {
            data[2] = locked ? 0x06 : 0x00;
            // Byte three is the carrier to noise ratio in quarters of a dB.
            if (data.size() > 3) {
                data[3] = locked ? carrier_to_noise : 0;
            }
            return;
        }
        if (_command == 0x02 && data.size() > si2168_b40.size()) {
            std::ranges::copy(si2168_b40, data.begin() + 1);
        }
        // The firmware version query answers two ASCII digits among its ten bytes.
        if (_command == 0x11 && data.size() == 10) {
            std::ranges::copy(std::array<std::uint8_t, 4>{'4', '0', 2, 2}, data.begin() + 6);
        }
    }

    /// The value of pipe before any selection, and the one for a selection left to the chip.
    static constexpr int no_selection = -2;
    static constexpr int automatic_pipe = -1;

    /// The ratio answered while locked, 25 dB.
    static constexpr std::uint8_t carrier_to_noise = 100;

    /// The last physical layer pipe selected.
    std::atomic<int> pipe = no_selection;
    /// Whether the last boot command was accepted.
    std::atomic<bool> booted = false;
    /// Whether there is a signal to lock on.
    std::atomic<bool> locked = true;

private:
    std::uint32_t _expected;
    std::uint32_t _crc = 0;
    std::uint8_t _command = 0;
    bool _downloading = false;
    bool _refused = false;
};

/// A Si2157 A30 that runs from its ROM and has finished whatever it is asked.
class SimulatedTuner final : public Chip {
public:
    void receive(std::span<const std::uint8_t> data) override { _command = data.empty() ? 0 : data.front(); }

    void answer(std::span<std::uint8_t> data) override
    {
        // Clear to send, and the tune complete bit.
        data[0] = 0x81;
        if (_command == 0x02 && data.size() == 13) {
            std::ranges::copy(std::array<std::uint8_t, 4>{'A', 57, '3', '0'}, data.begin() + 1);
            data[12] = 0x50;
        }
        // An impossible crystal trim says the chip has not been started yet.
        if (_command == 0x15 && data.size() == 4) {
            data[2] = 0xFF;
            data[3] = 0xFF;
        }
        if (_command == 0x11 && data.size() == 10) {
            std::ranges::copy(std::array<std::uint8_t, 3>{'3', '0', 5}, data.begin() + 6);
        }
        // The statistics query: byte three is the strength in dBm, signed.
        if (_command == 0x42 && data.size() > 3) {
            data[3] = static_cast<std::uint8_t>(strength);
        }
    }

    /// The strength answered, in dBm.
    static constexpr std::int8_t strength = -42;

private:
    std::uint8_t _command = 0;
};

/// A sound chip whose answers are damaged now and then, in a way its seed makes repeatable.
class CorruptingChip final : public Chip {
public:
    /// @param sound The chip behind, which must outlive this one.
    /// @param seed Chooses which answers are damaged and how.
    CorruptingChip(Chip& sound, std::uint32_t seed) : _sound(sound), _random(seed) {}

    void receive(std::span<const std::uint8_t> data) override { _sound.receive(data); }

    void answer(std::span<std::uint8_t> data) override
    {
        _sound.answer(data);
        // One answer in four, so that a probe gets past its first questions often enough to ask more.
        if (data.empty() || _random() % 4 != 0) {
            return;
        }
        ++damaged;
        const std::size_t first = _random() % data.size();
        for (std::size_t index = first; index < data.size(); ++index) {
            data[index] = static_cast<std::uint8_t>(_random());
        }
    }

    /// The number of answers damaged.
    int damaged = 0;

private:
    Chip& _sound;
    std::minstd_rand _random;
};

/// A firmware image in the 17 byte format si2168 recognises: a length, then that many command bytes.
inline std::vector<std::uint8_t> sound_image()
{
    std::vector<std::uint8_t> image;
    for (int chunk = 0; chunk < 40; ++chunk) {
        image.push_back(16);
        for (int byte = 0; byte < 16; ++byte) {
            image.push_back(static_cast<std::uint8_t>(0x20 + chunk + byte));
        }
    }
    return image;
}

/// @return The CRC a demodulator computes over the command bytes of such an image.
inline std::uint32_t command_crc(std::span<const std::uint8_t> image)
{
    std::uint32_t crc = 0;
    for (std::size_t offset = 0; offset + 17 <= image.size(); offset += 17) {
        crc = crc32(image.subspan(offset + 1, 16), crc);
    }
    return crc;
}

}  // namespace qvn::testing
