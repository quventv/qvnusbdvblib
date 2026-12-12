// SPDX-License-Identifier: GPL-2.0-only
#include "usb_listing.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <utility>

namespace qvn {
namespace {

using Json = nlohmann::json;

/// @return A number of one to three decimal digits up to 255, or nothing.
std::optional<std::uint8_t> small_number(std::string_view text) noexcept
{
    unsigned value = 0;
    const auto [end, status] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || text.size() > 3 || status != std::errc{} || end != text.data() + text.size() || value > 255) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(value);
}

Json described(const ClaimedDevice& claimed)
{
    const UsbDevice& device = claimed.device;
    Json ports = Json::array();
    for (const std::uint8_t port : device.port_path()) {
        ports.push_back(port);
    }
    return Json{{"vendor", std::format("{:04x}", device.vendor)}, {"product", std::format("{:04x}", device.product)}, {"bus", device.bus},
                {"address", device.address}, {"port_path", std::move(ports)}, {"serial", claimed.serial ? Json(*claimed.serial) : Json(nullptr)},
                {"driver", claimed.driver}};
}

/// @return The text of a line; a character that is not text is replaced, so that no device can make a line unwritable.
std::string line_of(const Json& document)
{
    return document.dump(-1, ' ', false, Json::error_handler_t::replace);
}

}  // namespace

std::optional<DeviceSelector> DeviceSelector::parse(std::string_view text) noexcept
{
    const std::size_t colon = text.find(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const auto bus = small_number(text.substr(0, colon));
    const auto address = small_number(text.substr(colon + 1));
    if (!bus || !address) {
        return std::nullopt;
    }
    return DeviceSelector(*bus, *address);
}

std::optional<UsbDevice> select_device(std::span<const UsbDevice> claimed, const DeviceSelector& selector)
{
    const auto found = std::ranges::find_if(claimed, [&](const UsbDevice& device) { return selector.matches(device); });
    return found == claimed.end() ? std::nullopt : std::optional<UsbDevice>(*found);
}

bool same_place(const UsbDevice& first, const UsbDevice& second) noexcept
{
    if (first.depth == 0 || second.depth == 0) {
        // Without ports, the address names the place.
        return first.bus == second.bus && first.address == second.address;
    }
    return first.bus == second.bus && std::ranges::equal(first.port_path(), second.port_path());
}

std::vector<UsbDevice> at_place(std::span<const UsbDevice> devices, const UsbDevice& place)
{
    std::vector<UsbDevice> found;
    std::ranges::copy_if(devices, std::back_inserter(found), [&](const UsbDevice& device) { return same_place(device, place); });
    return found;
}

void DepartureLedger::operator()(UsbChange change, const UsbDevice& device)
{
    const std::pair place{device.bus, device.address};
    switch (change) {
    case UsbChange::arrived:
        if (auto claimed = _claim(device)) {
            _tell(change, _known.insert_or_assign(place, std::move(*claimed)).first->second);
        }
        return;
    case UsbChange::left:
        if (const auto kept = _known.find(place); kept != _known.end()) {
            _tell(change, kept->second);
            _known.erase(kept);
        }
        return;
    }
    std::unreachable();
}

std::string_view name_of(UsbChange change) noexcept
{
    switch (change) {
    case UsbChange::arrived: return "arrived";
    case UsbChange::left: return "left";
    }
    std::unreachable();
}

std::string listing_line(std::size_t seen, std::span<const ClaimedDevice> claimed)
{
    Json devices = Json::array();
    for (const ClaimedDevice& device : claimed) {
        devices.push_back(described(device));
    }
    return line_of(Json{{"seen", seen}, {"devices", std::move(devices)}});
}

std::string change_line(UsbChange change, const ClaimedDevice& device)
{
    Json document = described(device);
    document["event"] = name_of(change);
    return line_of(document);
}

std::string ready_line()
{
    return line_of(Json{{"event", "ready"}});
}

}  // namespace qvn
