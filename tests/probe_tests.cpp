// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Runs the unmodified probe code of the hosted drivers against scripted chips. One case per argument.

#include "kernel/solohd_chips.h"
#include "kernel_messages.hpp"
#include "support/captured_error.hpp"
#include "support/check.hpp"
#include "support/chips.hpp"

#include <qvnusbdvb/device.h>
#include <qvnusbdvb/kernel.h>
#include <qvnusbdvb/usb.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

namespace {

using qvn::testing::check;
using qvn::testing::Chip;
using qvn::testing::demodulator_address;
using qvn::testing::FailingChip;
using qvn::testing::no_such_part;
using qvn::testing::ReadyChip;
using qvn::testing::si2168_b40;
using qvn::testing::SilentChip;
using qvn::testing::tuner_address;

/// A bus with a chip at some addresses; every other address is not acknowledged.
class ScriptedBus final {
public:
    /// @param address Where the chip answers.
    /// @param chip The chip, which must outlive the bus.
    void place(std::uint16_t address, Chip& chip) { _chips.emplace(address, &chip); }

    /// @return How far the drivers got on this bus.
    [[nodiscard]] qvn_attach attach()
    {
        const qvn_i2c_bus bus{&ScriptedBus::transfer, this};
        return qvn_attach_solohd_chips(&bus);
    }

private:
    /// Answers one message; an address without a chip is not acknowledged.
    /// @param context The bus.
    /// @param address The 7-bit address.
    /// @param read Non-zero to read from the chip.
    /// @param data The bytes of the message.
    /// @param length The number of bytes.
    /// @return Zero, or a negative errno when the address is not acknowledged.
    static int transfer(void* context, std::uint16_t address, int read, std::uint8_t* data, std::uint16_t length)
    {
        const auto& chips = static_cast<ScriptedBus*>(context)->_chips;
        const auto chip = chips.find(address);
        if (chip == chips.end()) {
            return -ENXIO;
        }
        const std::span<std::uint8_t> bytes(data, length);
        if (read != 0 && length != 0) {
            std::ranges::fill(bytes, std::uint8_t{0});
            ++chip->second->reads;
            chip->second->answer(bytes);
        }
        else if (length != 0) {
            chip->second->receive(bytes);
        }
        return 0;
    }

    /// The chips, by address.
    std::map<std::uint16_t, Chip*> _chips;
};

/// One identifier of each family of hosted drivers, so that a family cannot leave the build unnoticed.
void claims_every_family()
{
    constexpr std::array<std::tuple<std::uint16_t, std::uint16_t, std::string_view>, 12> families{{
        {0x0572, 0xc68a, "dvb_usb_dvbsky"}, {0x0bda, 0x2838, "dvb_usb_rtl28xxu"}, {0x0ccd, 0x0093, "dvb_usb_af9035"},
        {0x2040, 0x7050, "dvb_usb_dib0700"}, {0x9022, 0xd660, "dw2102"}, {0x09c0, 0x0202, "dvb_usb_gp8psk"},
        {0x14f7, 0x0500, "dvb_usb_technisat_usb2"}, {0x187f, 0x0010, "smsusb"}, {0x0b48, 0x1008, "ttusb-dec"},
        {0x2040, 0x7200, "au0828"}, {0x0af7, 0x0101, "b2c2_flexcop_usb"}, {0x2040, 0x8268, "em28xx"},
    }};
    for (const auto& [vendor, product, expected] : families) {
        const char* driver = qvn_usb_driver_for(vendor, product);
        check(driver != nullptr && std::string_view(driver) == expected,
            std::format("{} to claim {:04x}:{:04x}, not {}", expected, vendor, product, driver ? driver : "nothing"));
    }
}

/// Identifiers two drivers list offer both, the first being the one the probe names.
void two_drivers_claim_one_identifier()
{
    check(qvn_usb_candidates(0x0ccd, 0x10b2) == 2 && qvn_usb_candidates(0x05d8, 0x8109) == 2, "two drivers for each");
    check(qvn_usb_candidates(0x2040, 0x8268) == 1 && qvn_usb_candidates(0x05ac, 0x8268) == 0, "one for the soloHD, none for a stranger");
}

/// em28xx lists the identifier of the WinTV-soloHD.
void claims_solohd()
{
    const char* driver = qvn_usb_driver_for(0x2040, 0x8268);
    check(driver != nullptr && std::string_view(driver) == "em28xx", "em28xx to claim the device");
}

/// No driver claims a device it does not list.
void ignores_strangers()
{
    // The zero pair is the entry ending a device table.
    check(qvn_usb_driver_for(0, 0) == nullptr, "no driver for the pair that ends a table");
    check(qvn_usb_driver_for(0x2040, 0) == nullptr, "no driver for the vendor alone");
    check(qvn_usb_driver_for(0, 0x8268) == nullptr, "no driver for the product alone");
    check(qvn_usb_driver_for(0x05ac, 0x8268) == nullptr, "no driver for the product of another vendor");
}

/// A demodulator that does not acknowledge is refused.
void empty_bus()
{
    ScriptedBus bus;
    check(bus.attach() == QVN_ATTACH_NO_DEMODULATOR, "no demodulator on an empty bus");
}

/// A demodulator that never answers is given up after the driver's timeout.
void silent_demodulator()
{
    SilentChip demodulator;
    ScriptedBus bus;
    bus.place(demodulator_address, demodulator);
    const auto started = std::chrono::steady_clock::now();
    const qvn_attach reached = bus.attach();
    const auto waited = std::chrono::steady_clock::now() - started;
    // si2168 polls 140 ms; a broken shim clock returns instantly.
    check(reached == QVN_ATTACH_NO_DEMODULATOR && demodulator.reads > 1, "the silent chip to be polled and refused");
    check(waited >= std::chrono::milliseconds(130) && waited < std::chrono::seconds(5),
          std::format("the driver's own timeout, got {} ms over {} reads",
                      std::chrono::duration_cast<std::chrono::milliseconds>(waited).count(), demodulator.reads));
}

/// The error bit of the command protocol stops the probe at the first answer.
void failing_demodulator()
{
    FailingChip demodulator;
    ScriptedBus bus;
    bus.place(demodulator_address, demodulator);
    check(bus.attach() == QVN_ATTACH_NO_DEMODULATOR && demodulator.reads == 1, "a refusal at the first answer");
}

/// A part revision si2168 does not know is refused.
void unknown_demodulator()
{
    ReadyChip demodulator(no_such_part);
    ScriptedBus bus;
    bus.place(demodulator_address, demodulator);
    check(bus.attach() == QVN_ATTACH_NO_DEMODULATOR, "an unknown revision to be refused");
}

/// What a driver says about a chip it refuses reaches the log, at the level asked for.
void a_refusal_is_explained()
{
    const auto attach = [] {
        ReadyChip demodulator(no_such_part);
        ScriptedBus bus;
        bus.place(demodulator_address, demodulator);
        check(bus.attach() == QVN_ATTACH_NO_DEMODULATOR, "the refusal");
    };
    const std::string explained = qvn::testing::captured_error(attach);
    // The reason is a debug message a Linux build omits.
    check(explained.find("warn: driver: WARN:") != std::string::npos && explained.find("probe failed = -19") != std::string::npos,
          std::format("the refusal the drivers report, got '{}'", explained));
    qvn::set_kernel_log_threshold(qvn::LogLevel::error);
    check(qvn::testing::captured_error(attach).empty(), "nothing below the level asked for");
}

/// A refusal by the project's own kernel side warns.
void our_refusals_warn()
{
    qvn_usb_description stranger{};
    stranger.vendor = 0x05ac;
    stranger.product = 0x8268;
    const std::string said = qvn::testing::captured_error(
        [&] { check(qvn_device_bind(nullptr, &stranger, 0) == nullptr, "no binding for a stranger"); });
    check(said.find("warn: driver: ERR: qvnusbdvb: no hosted driver claims") != std::string::npos,
          std::format("our own refusal at warn, got '{}'", said));
}

/// The demodulator attaches and the absent tuner behind it is refused.
void demodulator_alone()
{
    ReadyChip demodulator(si2168_b40);
    ScriptedBus bus;
    bus.place(demodulator_address, demodulator);
    check(bus.attach() == QVN_ATTACH_NO_TUNER, "the absent tuner to be refused");
}

/// Both chips attach and release, repeatedly.
void both_chips()
{
    ReadyChip demodulator(si2168_b40);
    ReadyChip tuner({});
    ScriptedBus bus;
    bus.place(demodulator_address, demodulator);
    bus.place(tuner_address, tuner);
    // Attaching repeatedly shows that a release leaves nothing behind.
    constexpr int rounds = 50;
    for (int round = 0; round < rounds; ++round) {
        check(bus.attach() == QVN_ATTACH_COMPLETE, std::format("both chips to attach in round {}", round));
    }
    check(tuner.reads == rounds, "the tuner to be asked once a round");
}

}  // namespace

int main(int argc, char* argv[])
{
    qvn_kernel_start(nullptr);
    return qvn::testing::run_case(argc, argv, {
        {"claims_solohd", claims_solohd},
        {"claims_every_family", claims_every_family},
        {"two_drivers_claim_one_identifier", two_drivers_claim_one_identifier},
        {"ignores_strangers", ignores_strangers},
        {"empty_bus", empty_bus},
        {"silent_demodulator", silent_demodulator},
        {"failing_demodulator", failing_demodulator},
        {"unknown_demodulator", unknown_demodulator},
        {"demodulator_alone", demodulator_alone},
        {"a_refusal_is_explained", a_refusal_is_explained},
        {"our_refusals_warn", our_refusals_warn},
        {"both_chips", both_chips},
    });
}
