// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Naming a device and writing it for a program. One case per argument.

#include "change_watch.hpp"
#include "support/check.hpp"
#include "usb_listing.hpp"
#include "wait_limit.hpp"

#include <nlohmann/json.hpp>

#include <sys/time.h>

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using nlohmann::json;
using qvn::ClaimedDevice;
using qvn::UsbDevice;
using qvn::testing::check;

namespace {

/// The stick the cases start from.
constexpr UsbDevice solo{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 5, .ports = {1, 3}, .depth = 2};
/// The same stick behind the same ports, under another address.
constexpr UsbDevice solo_again{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 9, .ports = {1, 3}, .depth = 2};
/// A stick behind other ports of the same bus.
constexpr UsbDevice other_port{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 6, .ports = {1, 4}, .depth = 2};
/// A stick behind the same ports of another bus.
constexpr UsbDevice other_bus{.vendor = 0x2040, .product = 0x8268, .bus = 3, .address = 5, .ports = {1, 3}, .depth = 2};
/// A stick one port deeper.
constexpr UsbDevice deeper{.vendor = 0x2040, .product = 0x8268, .bus = 2, .address = 7, .ports = {1, 3, 2}, .depth = 3};
/// A stick of a system that names no ports.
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

/// A source that answers from a script, one answer for each call, and asks for the stop once the script is spent.
class ScriptedChanges final {
public:
    /// What one call answers.
    using Answer = std::expected<std::vector<qvn::UsbEvent>, std::string>;

    /// @param stop The source of the request to stop.
    /// @param script The answers, one for each call.
    ScriptedChanges(std::stop_source& stop, std::vector<Answer> script) : _stop(&stop), _script(std::move(script)) {}

    /// Answers the next call of the script, or asks for the stop once the script is spent.
    /// @param wait How long the caller is told to wait at most.
    /// @return The answer.
    Answer poll(std::chrono::milliseconds wait)
    {
        waits.push_back(wait);
        if (_next >= _script.size()) {
            _stop->request_stop();
            return std::vector<qvn::UsbEvent>{};
        }
        return _script[_next++];
    }

    /// The time each call was told to wait.
    std::vector<std::chrono::milliseconds> waits;

private:
    /// The source of the request to stop.
    std::stop_source* _stop;
    /// The answers, one for each call.
    std::vector<Answer> _script;
    /// The answer the next call gets.
    std::size_t _next = 0;
};

static_assert(qvn::ChangeSource<ScriptedChanges>);

/// The changes one call answers.
using Events = std::vector<qvn::UsbEvent>;

/// Writes what a watch told, as the lines of one log.
struct Tale {
    /// The lines, in the order they were told.
    std::vector<std::string> lines;

    /// Tells a change.
    /// @param change What happened.
    /// @param device The device it happened to.
    void change(qvn::UsbChange change, const UsbDevice& device)
    {
        lines.push_back(std::string(qvn::name_of(change)) + " " + std::to_string(device.bus) + ":" + std::to_string(device.address));
    }
    /// Tells the end of the list of the attached devices.
    void listed() { lines.emplace_back("listed"); }
};

void a_watch_that_is_stopped_at_once_tells_the_attached_devices_and_ends()
{
    std::stop_source stopped;
    stopped.request_stop();
    ScriptedChanges source(stopped, {Events{{qvn::UsbChange::arrived, solo}, {qvn::UsbChange::arrived, other_port}}, Events{{qvn::UsbChange::left, solo}}});
    Tale tale;
    const auto result = qvn::follow_changes(source, stopped.get_token(), [&](auto change, const UsbDevice& device) { tale.change(change, device); }, [&] { tale.listed(); });
    check(result.has_value(), "a watch that is stopped to end without a reason");
    check(tale.lines == std::vector<std::string>{"arrived 2:5", "arrived 2:6", "listed"}, "the two attached devices and then the end of the list, and nothing after");
    check(source.waits == std::vector{std::chrono::milliseconds::zero()}, "one call, which does not wait");
}

void the_end_of_the_list_comes_before_the_changes_that_follow()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {Events{{qvn::UsbChange::arrived, solo}}, Events{{qvn::UsbChange::left, solo}, {qvn::UsbChange::arrived, solo_again}}, Events{}});
    Tale tale;
    const auto result = qvn::follow_changes(source, stopped.get_token(), [&](auto change, const UsbDevice& device) { tale.change(change, device); }, [&] { tale.listed(); });
    check(result.has_value(), "a watch that ends when stopped to end without a reason");
    check(tale.lines == std::vector<std::string>{"arrived 2:5", "listed", "left 2:5", "arrived 2:9"}, "the changes in the order they happened, the end of the list among them once");
    const std::chrono::milliseconds zero = std::chrono::milliseconds::zero();
    check(source.waits == std::vector({zero, qvn::watch_period, qvn::watch_period, qvn::watch_period}), "the first call not to wait and every later call to wait one period");
}

void a_source_that_fails_ends_the_watch_with_its_reason()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {std::unexpected(std::string("the bus is gone"))});
    Tale tale;
    const auto result = qvn::follow_changes(source, stopped.get_token(), [&](auto change, const UsbDevice& device) { tale.change(change, device); }, [&] { tale.listed(); });
    check(!result && result.error() == "the bus is gone", "the reason of the source to be the reason of the watch");
    check(tale.lines.empty() && source.waits.size() == 1, "no end of the list when the devices attached could not be read");
}

void a_source_that_fails_later_keeps_what_it_gave_before()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {Events{{qvn::UsbChange::arrived, solo}}, Events{{qvn::UsbChange::left, solo}}, std::unexpected(std::string("the bus is gone")), Events{{qvn::UsbChange::arrived, solo}}});
    Tale tale;
    const auto result = qvn::follow_changes(source, stopped.get_token(), [&](auto change, const UsbDevice& device) { tale.change(change, device); }, [&] { tale.listed(); });
    check(!result && result.error() == "the bus is gone", "the reason of the source");
    check(tale.lines == std::vector<std::string>{"arrived 2:5", "listed", "left 2:5"}, "what came before the failure told, and nothing from after it");
    check(source.waits.size() == 3, "no call once the source failed");
}

void a_stop_asked_among_the_changes_does_not_lose_the_rest_of_them()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {Events{}, Events{{qvn::UsbChange::left, solo}, {qvn::UsbChange::left, other_port}}, Events{{qvn::UsbChange::left, other_bus}}});
    Tale tale;
    const auto result = qvn::follow_changes(source, stopped.get_token(),
        [&](auto change, const UsbDevice& device) {
            tale.change(change, device);
            stopped.request_stop();
        },
        [&] { tale.listed(); });
    check(result.has_value(), "the stop to end the watch without a reason");
    check(tale.lines == std::vector<std::string>{"listed", "left 2:5", "left 2:6"}, "every change of the batch under way to be told, and none of the next");
}

void a_line_that_cannot_be_written_ends_the_watch_where_it_is()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {Events{{qvn::UsbChange::arrived, solo}}, Events{{qvn::UsbChange::left, solo}}});
    int told = 0;
    int listed = 0;
    bool refused = false;
    try {
        const auto result = qvn::follow_changes(source, stopped.get_token(), [&](auto, const UsbDevice&) { if (++told == 1) { throw std::runtime_error("no line"); } }, [&] { ++listed; });
        check(result.has_value(), "no result to come back from a watch that threw");
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused && told == 1 && listed == 0 && source.waits.size() == 1, "the refusal to reach the caller before the list ends or the source is asked again");
}

void a_device_attached_before_the_watch_is_told_as_it_left_with_its_serial()
{
    std::stop_source stopped;
    ScriptedChanges source(stopped, {Events{{qvn::UsbChange::arrived, solo}}, Events{{qvn::UsbChange::left, solo}}, Events{}});
    std::vector<std::pair<qvn::UsbChange, std::optional<std::string>>> told;
    qvn::DepartureLedger ledger([](const UsbDevice& device) { return std::optional<ClaimedDevice>(ClaimedDevice{.device = device, .driver = "em28xx", .serial = "ATTACHED"}); },
                                [&](qvn::UsbChange change, const ClaimedDevice& claimed) { told.emplace_back(change, claimed.serial); });
    const auto result = qvn::follow_changes(source, stopped.get_token(), std::ref(ledger), [] {});
    check(result.has_value(), "the watch to end when stopped");
    check(told.size() == 2 && told[0].first == qvn::UsbChange::arrived && told[1].first == qvn::UsbChange::left && told[1].second == "ATTACHED",
          "the departure of a device attached before the watch to carry the serial it arrived with");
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

void a_departure_that_cannot_be_told_is_told_again()
{
    int calls = 0;
    std::vector<std::string> serials;
    qvn::DepartureLedger ledger([](const UsbDevice& device) { return std::optional<ClaimedDevice>(ClaimedDevice{.device = device, .driver = "em28xx", .serial = "KEPT"}); },
                                [&](qvn::UsbChange, const ClaimedDevice& claimed) {
                                    if (++calls == 2) { throw std::runtime_error("the line cannot be written"); }
                                    serials.push_back(claimed.serial.value_or(""));
                                });
    ledger(qvn::UsbChange::arrived, solo);
    bool refused = false;
    try {
        ledger(qvn::UsbChange::left, solo);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused, "the failure of the line to reach the caller");
    ledger(qvn::UsbChange::left, solo);
    check(serials == std::vector<std::string>{"KEPT", "KEPT"}, "the device not to be forgotten before its departure is told");
}

void a_wait_is_split_into_seconds_and_microseconds()
{
    using namespace std::chrono_literals;
    for (const auto& [wait, seconds, microseconds] : std::initializer_list<std::tuple<std::chrono::microseconds, long, long>>{
             {0us, 0, 0}, {200ms, 0, 200'000}, {999'999us, 0, 999'999}, {1s, 1, 0}, {2'500ms, 2, 500'000}}) {
        const timeval split = qvn::WaitLimit(wait).as_timeval();
        check(split.tv_sec == seconds && split.tv_usec == microseconds, "a wait of " + std::to_string(wait.count()) + " microseconds");
    }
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
        {"the_end_of_the_list_comes_before_the_changes_that_follow", the_end_of_the_list_comes_before_the_changes_that_follow},
        {"a_source_that_fails_ends_the_watch_with_its_reason", a_source_that_fails_ends_the_watch_with_its_reason},
        {"a_source_that_fails_later_keeps_what_it_gave_before", a_source_that_fails_later_keeps_what_it_gave_before},
        {"a_stop_asked_among_the_changes_does_not_lose_the_rest_of_them", a_stop_asked_among_the_changes_does_not_lose_the_rest_of_them},
        {"a_line_that_cannot_be_written_ends_the_watch_where_it_is", a_line_that_cannot_be_written_ends_the_watch_where_it_is},
        {"a_device_attached_before_the_watch_is_told_as_it_left_with_its_serial", a_device_attached_before_the_watch_is_told_as_it_left_with_its_serial},
        {"a_device_that_leaves_is_told_as_it_arrived", a_device_that_leaves_is_told_as_it_arrived},
        {"a_device_nobody_claims_is_never_told", a_device_nobody_claims_is_never_told},
        {"a_device_that_leaves_without_arriving_is_not_told", a_device_that_leaves_without_arriving_is_not_told},
        {"a_device_that_arrives_again_replaces_the_one_remembered", a_device_that_arrives_again_replaces_the_one_remembered},
        {"two_devices_on_one_bus_are_remembered_apart", two_devices_on_one_bus_are_remembered_apart},
        {"a_line_that_cannot_be_told_does_not_lose_the_device", a_line_that_cannot_be_told_does_not_lose_the_device},
        {"a_departure_that_cannot_be_told_is_told_again", a_departure_that_cannot_be_told_is_told_again},
        {"a_wait_is_split_into_seconds_and_microseconds", a_wait_is_split_into_seconds_and_microseconds},
    });
}
