// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Naming a device and writing it for a program. One case per argument.

#include "support/check.hpp"

#include "usb_listing.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using qvn::ClaimedDevice;
using qvn::UsbDevice;
using qvn::testing::check;

namespace {

constexpr UsbDevice solo{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 5, .ports = {1, 3}, .depth = 2};
constexpr UsbDevice solo_again{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 9, .ports = {1, 3}, .depth = 2};
constexpr UsbDevice other_port{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 6, .ports = {1, 4}, .depth = 2};
constexpr UsbDevice other_bus{.vendor = 0x2040, .product = 0x8268, .bus = 3, .address = 5, .ports = {1, 3}, .depth = 2};
constexpr UsbDevice deeper{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 7, .ports = {1, 3, 2}, .depth = 3};
constexpr UsbDevice without_ports{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 5};

void a_selector_names_a_bus_and_an_address()
{
    const auto selector = qvn::DeviceSelector::parse("2:5");
    check(selector && selector->matches(solo) && !selector->matches(solo_again) && !selector->matches(other_bus), "2:5 to name bus 2, address 5");
    const auto edges = qvn::DeviceSelector::parse("0:255");
    check(edges && edges->matches(UsbDevice{.bus = 0, .address = 255}), "the ends of the range to be named");
}

void a_selector_refuses_what_is_not_a_place()
{
    for (const char* text : {"", "2", "2:", ":5", "2:5:1", "256:1", "1:256", "-1:2", "+1:2", " 1:2", "1: 2", "1:2 ", "a:b", "1;2", "0x1:2", "1:2e0", "1111:2"}) {
        check(!qvn::DeviceSelector::parse(text), std::string("the text '") + text + "' to name no place");
    }
}

void a_selector_picks_the_claimed_device_at_its_place()
{
    const std::vector<UsbDevice> claimed{solo, other_port, other_bus};
    const auto picked = qvn::select_device(claimed, *qvn::DeviceSelector::parse("2:6"));
    check(picked && picked->address == 6 && picked->bus == 2 && picked->depth == 2, "the device at bus 2, address 6 to be the one chosen");
    check(!qvn::select_device(claimed, *qvn::DeviceSelector::parse("2:7")), "no device where none is attached");
    check(!qvn::select_device({}, *qvn::DeviceSelector::parse("2:5")), "no device from an empty list");
}

void a_place_is_the_bus_and_the_ports()
{
    check(qvn::same_place(solo, solo_again), "the same ports to be the same place whatever the address");
    check(!qvn::same_place(solo, other_port) && !qvn::same_place(solo, other_bus) && !qvn::same_place(solo, deeper), "another port, bus or depth to be another place");
    check(qvn::same_place(solo, without_ports) && !qvn::same_place(solo_again, without_ports) && qvn::same_place(without_ports, without_ports),
          "no ports on one device to make the address the place");
    check(!qvn::same_place(without_ports, UsbDevice{.bus = 2, .address = 6}), "no ports on either device to compare the addresses");
}

void only_the_chosen_place_is_followed()
{
    const std::vector listed{other_port, solo_again, other_bus, deeper};
    const auto followed = qvn::at_place(listed, solo);
    check(followed.size() == 1 && followed.front().address == solo_again.address, "the device that came back to the place to be the only one followed");
    check(qvn::at_place(std::vector{other_port, other_bus}, solo).empty(), "nothing to follow when nothing came back there");
}

void the_listing_is_one_line_of_json()
{
    const std::vector claimed{ClaimedDevice{solo, "em28xx", "A1B2"}, ClaimedDevice{other_port, "dvb-usb-v2", std::nullopt}};
    const std::string line = qvn::listing_line(7, claimed);
    check(line.find('\n') == std::string::npos, "one line");
    const json parsed = json::parse(line);
    check(parsed == json::parse(R"({"seen":7,"devices":[
        {"vendor":"2040","product":"8268","bus":2,"address":5,"port_path":[1,3],"serial":"A1B2","driver":"em28xx"},
        {"vendor":"2040","product":"8268","bus":2,"address":6,"port_path":[1,4],"serial":null,"driver":"dvb-usb-v2"}]})"),
          "the devices as the documents say, got " + line);
    check(json::parse(qvn::listing_line(3, {})) == json::parse(R"({"seen":3,"devices":[]})"), "no device is an empty list");
}

void a_change_is_one_line_of_json()
{
    const ClaimedDevice device{solo, "em28xx", std::nullopt};
    const json arrived = json::parse(qvn::change_line(qvn::UsbChange::arrived, device));
    const json left = json::parse(qvn::change_line(qvn::UsbChange::left, device));
    check(arrived.value("event", "") == "arrived" && left.value("event", "") == "left", "the events named");
    check(arrived.contains("port_path") && arrived["port_path"] == json({1, 3}) && arrived["serial"].is_null(), "the same fields as the listing");
    check(json::parse(qvn::ready_line()) == json::parse(R"({"event":"ready"})"), "the ready line");
}

void a_serial_that_is_not_text_cannot_spoil_a_line()
{
    const ClaimedDevice device{solo, "em28xx", std::string("A\xff\x01Z")};
    const std::string line = qvn::change_line(qvn::UsbChange::arrived, device);
    const json parsed = json::parse(line);
    check(parsed["serial"].is_string() && line.find('\n') == std::string::npos, "a line that reads back, got " + line);
}

void a_device_that_is_not_attached_has_no_serial()
{
    const qvn::Log log(qvn::LogLevel::error);
    const auto bus = qvn::UsbBus::open(log);
    qvn::testing::require(bus.has_value(), "libusb to start");
    check(!bus->serial_of(UsbDevice{.vendor = 0x2040, .product = 0x8268, .bus = 250, .address = 250}), "no serial for a device nothing holds");
}

void a_watch_that_is_stopped_at_once_tells_the_attached_devices_and_ends()
{
    const qvn::Log log(qvn::LogLevel::error);
    const auto bus = qvn::UsbBus::open(log);
    qvn::testing::require(bus.has_value(), "libusb to start");
    std::stop_source stopped;
    stopped.request_stop();
    int listed = 0;
    int departures = 0;
    const auto result = bus->watch(
        stopped.get_token(),
        [&](qvn::UsbChange change, const UsbDevice&) { departures += change == qvn::UsbChange::left ? 1 : 0; },
        [&] { check(++listed == 1, "the end of the list to be told once"); });
    // Either the list or a reason.
    check(!result ? !result.error().empty() && listed == 0 : listed == 1 && departures == 0, "a list, or a reason, and no departure of a device nobody saw arrive");
}

/// What a ledger told, in order.
using Told = std::vector<std::pair<qvn::UsbChange, ClaimedDevice>>;

void a_device_that_leaves_is_told_as_it_arrived()
{
    Told told;
    int asked = 0;
    qvn::DepartureLedger ledger(
        [&](const UsbDevice& device) -> std::optional<ClaimedDevice> {
            ++asked;
            return ClaimedDevice{.device = device, .driver = "em28xx", .serial = "ARRIVED"};
        },
        [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed); });
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::left, solo);
    check(told.size() == 2 && told[0].first == qvn::UsbChange::arrived && told[1].first == qvn::UsbChange::left, "an arrival and then a departure");
    check(told[1].second.serial == "ARRIVED" && told[1].second.driver == "em28xx", "the departure to repeat what the arrival told");
    check(asked == 1, "a departure to ask no driver");
    ledger(qvn::UsbChange::left, solo);
    check(told.size() == 2, "a second departure of the same device to be told no more");
}

void a_device_nobody_claims_is_never_told()
{
    Told told;
    qvn::DepartureLedger ledger([](const UsbDevice&) { return std::optional<ClaimedDevice>(); },
                                [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed); });
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::left, solo);
    check(told.empty(), "a device no driver claims to be told neither arriving nor leaving");
}

void a_device_that_leaves_without_arriving_is_not_told()
{
    Told told;
    qvn::DepartureLedger ledger([](const UsbDevice& device) { return std::optional<ClaimedDevice>(ClaimedDevice{.device = device, .driver = "em28xx"}); },
                                [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed); });
    ledger(qvn::UsbChange::left, solo);
    check(told.empty(), "a departure nobody saw arrive to be left out");
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::left, other_port);
    check(told.size() == 1, "a departure from another place to leave the device that arrived where it is");
}

void a_device_that_arrives_again_replaces_the_one_remembered()
{
    Told told;
    int asked = 0;
    qvn::DepartureLedger ledger(
        [&](const UsbDevice& device) -> std::optional<ClaimedDevice> {
            return ClaimedDevice{.device = device, .driver = "em28xx", .serial = ++asked == 1 ? "FIRST" : "SECOND"};
        },
        [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed); });
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::left, solo);
    check(told.size() == 3 && told[2].second.serial == "SECOND", "the departure to repeat the latest arrival at that place");
}

void two_devices_on_one_bus_are_remembered_apart()
{
    Told told;
    qvn::DepartureLedger ledger(
        [](const UsbDevice& device) {
            return std::optional<ClaimedDevice>(ClaimedDevice{.device = device, .driver = "em28xx", .serial = device.address == solo.address ? "FIRST" : "SECOND"});
        },
        [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed); });
    ledger(qvn::UsbChange::arrived, solo);
    ledger(qvn::UsbChange::arrived, other_port);
    ledger(qvn::UsbChange::left, other_port);
    check(told.size() == 3 && told[2].second.serial == "SECOND", "the device that left to be the second, with its own serial number");
    ledger(qvn::UsbChange::left, solo);
    check(told.size() == 4 && told[3].second.serial == "FIRST", "the first device to leave after the second, with its own serial number");
    ledger(qvn::UsbChange::left, other_port);
    check(told.size() == 4, "a device that left to be told once");
}

void a_line_that_cannot_be_told_does_not_lose_the_device()
{
    int calls = 0;
    std::vector<std::string> serials;
    qvn::DepartureLedger ledger([](const UsbDevice& device) { return std::optional<ClaimedDevice>(ClaimedDevice{.device = device, .driver = "em28xx", .serial = "KEPT"}); },
                                [&](qvn::UsbChange, const ClaimedDevice& claimed) {
                                    if (++calls == 1) { throw std::runtime_error("the line cannot be written"); }
                                    serials.push_back(claimed.serial.value_or(""));
                                });
    bool refused = false;
    try {
        ledger(qvn::UsbChange::arrived, solo);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused, "the failure of the line to reach the caller, which ends the watch");
    ledger(qvn::UsbChange::left, solo);
    check(serials == std::vector<std::string>{"KEPT"}, "the device whose arrival could not be told to be told as it left, with its serial number");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"a_selector_names_a_bus_and_an_address", a_selector_names_a_bus_and_an_address},
        {"a_selector_refuses_what_is_not_a_place", a_selector_refuses_what_is_not_a_place},
        {"a_selector_picks_the_claimed_device_at_its_place", a_selector_picks_the_claimed_device_at_its_place},
        {"a_place_is_the_bus_and_the_ports", a_place_is_the_bus_and_the_ports},
        {"only_the_chosen_place_is_followed", only_the_chosen_place_is_followed},
        {"the_listing_is_one_line_of_json", the_listing_is_one_line_of_json},
        {"a_change_is_one_line_of_json", a_change_is_one_line_of_json},
        {"a_serial_that_is_not_text_cannot_spoil_a_line", a_serial_that_is_not_text_cannot_spoil_a_line},
        {"a_device_that_is_not_attached_has_no_serial", a_device_that_is_not_attached_has_no_serial},
        {"a_watch_that_is_stopped_at_once_tells_the_attached_devices_and_ends", a_watch_that_is_stopped_at_once_tells_the_attached_devices_and_ends},
        {"a_device_that_leaves_is_told_as_it_arrived", a_device_that_leaves_is_told_as_it_arrived},
        {"a_device_nobody_claims_is_never_told", a_device_nobody_claims_is_never_told},
        {"a_device_that_leaves_without_arriving_is_not_told", a_device_that_leaves_without_arriving_is_not_told},
        {"a_device_that_arrives_again_replaces_the_one_remembered", a_device_that_arrives_again_replaces_the_one_remembered},
        {"two_devices_on_one_bus_are_remembered_apart", two_devices_on_one_bus_are_remembered_apart},
        {"a_line_that_cannot_be_told_does_not_lose_the_device", a_line_that_cannot_be_told_does_not_lose_the_device},
    });
}
