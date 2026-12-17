// SPDX-License-Identifier: GPL-2.0-only
#include "kernel_tuner.hpp"

#include "usb/handle.hpp"

#include <utility>

namespace qvn {
namespace {

/// @param delivery A delivery system of the bridge.
/// @return The delivery system as the C interface of the drivers names it.
qvn_delivery delivery_of(bridge::Delivery delivery) noexcept
{
    switch (delivery) {
    case bridge::Delivery::dvbt: return QVN_DELIVERY_DVBT;
    case bridge::Delivery::dvbt2: return QVN_DELIVERY_DVBT2;
    case bridge::Delivery::dvbc: return QVN_DELIVERY_DVBC;
    }
    std::unreachable();
}

/// @param result A result of the drivers.
/// @return The reason the bridge gives for a result of the drivers; an unknown result is a failure.
bridge::TunerError error_of(qvn_dvb_result result) noexcept
{
    switch (result) {
    case QVN_DVB_NOT_READY: return bridge::TunerError::not_ready;
    case QVN_DVB_REMOVED: return bridge::TunerError::removed;
    case QVN_DVB_OK:
    case QVN_DVB_FAILED: return bridge::TunerError::failed;
    }
    return bridge::TunerError::failed;
}

/// @param tuner The tuner of the drivers.
/// @return The systems the frontend of a tuner receives.
std::vector<bridge::Delivery> received_by(const qvn_tuner* tuner)
{
    std::vector<bridge::Delivery> received;
    for (const bridge::DeliveryRow& row : bridge::DeliveryTable().rows()) {
        if (qvn_tuner_receives(tuner, delivery_of(row.delivery))) {
            received.push_back(row.delivery);
        }
    }
    return received;
}

/// @param lowest The lowest value the frontend gives.
/// @param highest The highest value the frontend gives.
/// @return The limits of the frontend, or nothing where it gives no highest value or the ends are out of order.
std::optional<bridge::Range> range_of(std::uint32_t lowest, std::uint32_t highest) noexcept
{
    if (highest == 0 || lowest > highest) {
        return std::nullopt;
    }
    return bridge::Range{lowest, highest};
}

/// @param tuner The tuner of the drivers.
/// @param device The device the drivers are bound to.
/// @param description The descriptors of the device.
/// @param placement Where the device sits on the bus.
/// @return What the frontend and the device say of themselves.
bridge::Capabilities capabilities_of(const qvn_tuner* tuner, const qvn_device* device, const qvn_usb_description& description,
                                     const UsbPlacement& placement)
{
    qvn_capabilities reported{};
    qvn_tuner_capabilities(tuner, &reported);
    bridge::Capabilities capabilities;
    // Zero means unread; here alone it becomes unknown.
    if (description.vendor != 0) { capabilities.vendor_id = description.vendor; }
    if (description.product != 0) { capabilities.product_id = description.product; }
    UsbPlacement placed = placement;
    capabilities.bus = placed.bus;
    capabilities.port_path = std::move(placed.ports);
    capabilities.serial = std::move(placed.serial);
    if (const char* driver = qvn_device_driver(device)) {
        capabilities.driver = driver;
    }
    capabilities.frequency_hz = range_of(reported.frequency_min_hz, reported.frequency_max_hz);
    capabilities.symbol_rate = range_of(reported.symbol_rate_min, reported.symbol_rate_max);
    capabilities.multiple_plp = reported.multiple_stream;
    capabilities.fec_auto = reported.fec_auto;
    return capabilities;
}

}  // namespace

std::expected<std::unique_ptr<KernelTuner>, std::string> KernelTuner::open(const Log& log, UsbTransport& transport)
{
    qvn_usb_description description{};
    if (const qvn_usb_status status = transport.describe(description); status != QVN_USB_OK) {
        return std::unexpected("the device cannot be described");
    }
    std::string refusal = "no hosted driver accepted the device";
    // Some identifiers are claimed by two drivers; one fits.
    const int candidates = qvn_usb_candidates(description.vendor, description.product);
    for (int candidate = 0; candidate < candidates; ++candidate) {
        qvn_device* const device = qvn_device_bind(handle_of(transport), &description, candidate);
        if (device == nullptr) {
            continue;
        }
        qvn_tuner* const tuner = qvn_tuner_open();
        if (tuner != nullptr) {
            if (auto received = received_by(tuner); !received.empty()) {
                log.write(LogLevel::info, "{} is bound and receives {} delivery systems", qvn_tuner_name(tuner), received.size());
                return std::unique_ptr<KernelTuner>(new KernelTuner(log, transport, device, tuner, std::move(received),
                                                                    capabilities_of(tuner, device, description, transport.placement())));
            }
        }
        refusal = tuner != nullptr ? "the tuner receives no terrestrial or cable system" : "the driver bound the device and registered no tuner";
        log.write(LogLevel::info, "candidate driver {} of {}: {}", candidate + 1, candidates, refusal);
        qvn_tuner_close(tuner);
        qvn_device_unbind(device);
    }
    return std::unexpected(refusal);
}

KernelTuner::KernelTuner(const Log& log, UsbTransport& transport, qvn_device* device, qvn_tuner* tuner,
                         std::vector<bridge::Delivery> deliveries, bridge::Capabilities capabilities) :
    _log(log),
    _transport(transport),
    _device(device),
    _tuner(tuner),
    _name(qvn_tuner_name(tuner)),
    _deliveries(std::move(deliveries)),
    _capabilities(std::move(capabilities))
{
}

KernelTuner::~KernelTuner()
{
    release();
}

void KernelTuner::release() noexcept
{
    // The files close before the driver releases the device.
    qvn_tuner_close(std::exchange(_tuner, nullptr));
    qvn_device_unbind(std::exchange(_device, nullptr));
}

bool KernelTuner::present()
{
    if (_tuner != nullptr && _transport.removed()) {
        _log.write(LogLevel::warn, "the tuner was removed");
        release();
    }
    return _tuner != nullptr;
}

qvn_dvb_result KernelTuner::start(const bridge::TuneRequest& request) const
{
    if (const auto* terrestrial = request.terrestrial()) {
        return qvn_tuner_tune_terrestrial(_tuner, delivery_of(terrestrial->delivery), terrestrial->frequency_hz, terrestrial->bandwidth_hz,
                                          terrestrial->plp ? &*terrestrial->plp : nullptr);
    }
    const bridge::CableTune& cable = *request.cable();
    return qvn_tuner_tune_cable(_tuner, cable.frequency_hz, cable.symbol_rate);
}

std::expected<void, bridge::TunerError> KernelTuner::tune(const bridge::TuneRequest& request)
{
    if (!present()) {
        return std::unexpected(bridge::TunerError::removed);
    }
    const qvn_dvb_result result = start(request);
    if (result != QVN_DVB_OK) {
        return std::unexpected(present() ? error_of(result) : bridge::TunerError::removed);
    }
    return {};
}

std::expected<bridge::Signal, bridge::TunerError> KernelTuner::signal()
{
    if (!present()) {
        return std::unexpected(bridge::TunerError::removed);
    }
    qvn_signal signal = QVN_SIGNAL_NONE;
    const qvn_dvb_result result = qvn_tuner_signal(_tuner, &signal);
    if (result != QVN_DVB_OK) {
        return std::unexpected(present() ? error_of(result) : bridge::TunerError::removed);
    }
    switch (signal) {
    case QVN_SIGNAL_LOCKED: return bridge::Signal::locked;
    case QVN_SIGNAL_CARRIER: return bridge::Signal::carrier;
    case QVN_SIGNAL_NONE: break;
    }
    return bridge::Signal::none;
}

bridge::Measures KernelTuner::measures()
{
    qvn_measures read{};
    if (!present() || qvn_tuner_measures(_tuner, &read) != QVN_DVB_OK) {
        return {};
    }
    bridge::Measures measures;
    if (read.has_strength) {
        measures.strength_mdbm = read.strength_mdbm;
    }
    if (read.has_cnr) {
        measures.cnr_mdb = read.cnr_mdb;
    }
    if (read.has_quality) {
        measures.quality_percent = read.quality_percent;
    }
    return measures;
}

std::expected<bridge::TunerData, bridge::TunerError> KernelTuner::read(std::span<std::uint8_t> buffer)
{
    if (!present()) {
        return std::unexpected(bridge::TunerError::removed);
    }
    bridge::TunerData data;
    bool overflowed = false;
    const qvn_dvb_result result = qvn_tuner_read(_tuner, buffer.data(), buffer.size(), &data.length, &overflowed);
    if (result != QVN_DVB_OK) {
        return std::unexpected(present() ? error_of(result) : bridge::TunerError::removed);
    }
    data.overflowed = overflowed;
    return data;
}

void KernelTuner::stop()
{
    if (present()) {
        qvn_tuner_stop(_tuner);
    }
}

}  // namespace qvn
