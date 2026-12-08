// SPDX-License-Identifier: GPL-2.0-only
#include "kernel_tuner.hpp"

#include "usb/handle.hpp"

#include <utility>

namespace qvn {
namespace {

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

/// @return The terrestrial systems the frontend of a tuner receives.
std::vector<bridge::Delivery> terrestrial(const qvn_tuner* tuner)
{
    std::vector<bridge::Delivery> received;
    if (qvn_tuner_receives(tuner, QVN_DELIVERY_DVBT) != 0) {
        received.push_back(bridge::Delivery::dvbt);
    }
    if (qvn_tuner_receives(tuner, QVN_DELIVERY_DVBT2) != 0) {
        received.push_back(bridge::Delivery::dvbt2);
    }
    return received;
}

}  // namespace

std::expected<std::unique_ptr<KernelTuner>, std::string> KernelTuner::open(const Log& log, UsbTransport& transport)
{
    qvn_usb_description description{};
    if (const qvn_usb_status status = transport.describe(description); status != QVN_USB_OK) {
        return std::unexpected("the device cannot be described");
    }
    std::string refusal = "no hosted driver accepted the device";
    // A few identifiers are claimed by two drivers, of which one fits the hardware.
    const int candidates = qvn_usb_candidates(description.vendor, description.product);
    for (int candidate = 0; candidate < candidates; ++candidate) {
        qvn_device* const device = qvn_device_bind(handle_of(transport), &description, candidate);
        if (device == nullptr) {
            continue;
        }
        qvn_tuner* const tuner = qvn_tuner_open();
        if (tuner != nullptr) {
            if (auto received = terrestrial(tuner); !received.empty()) {
                return std::unique_ptr<KernelTuner>(new KernelTuner(log, transport, device, tuner, std::move(received)));
            }
        }
        refusal = tuner != nullptr ? "the tuner receives no terrestrial system" : "the driver bound the device and registered no tuner";
        log.write(LogLevel::info, "candidate driver {} of {}: {}", candidate + 1, candidates, refusal);
        qvn_tuner_close(tuner);
        qvn_device_unbind(device);
    }
    return std::unexpected(refusal);
}

KernelTuner::KernelTuner(const Log& log, UsbTransport& transport, qvn_device* device, qvn_tuner* tuner,
                         std::vector<bridge::Delivery> deliveries) :
    _log(log),
    _transport(transport),
    _device(device),
    _tuner(tuner),
    _name(qvn_tuner_name(tuner)),
    _deliveries(std::move(deliveries))
{
}

KernelTuner::~KernelTuner()
{
    release();
}

void KernelTuner::release() noexcept
{
    // The files are closed before the driver is told to let the device go.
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

std::expected<void, bridge::TunerError> KernelTuner::tune(const bridge::TuneRequest& request)
{
    if (!present()) {
        return std::unexpected(bridge::TunerError::removed);
    }
    const qvn_delivery delivery = request.delivery == bridge::Delivery::dvbt2 ? QVN_DELIVERY_DVBT2 : QVN_DELIVERY_DVBT;
    const qvn_dvb_result result = qvn_tuner_tune(_tuner, delivery, request.frequency_hz, request.bandwidth_hz,
                                                 request.plp ? &*request.plp : nullptr);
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
    if (read.has_strength != 0) {
        measures.strength_mdbm = read.strength_mdbm;
    }
    if (read.has_cnr != 0) {
        measures.cnr_mdb = read.cnr_mdb;
    }
    return measures;
}

std::expected<bridge::TunerData, bridge::TunerError> KernelTuner::read(std::span<std::uint8_t> buffer)
{
    if (!present()) {
        return std::unexpected(bridge::TunerError::removed);
    }
    bridge::TunerData data;
    int overflowed = 0;
    const qvn_dvb_result result = qvn_tuner_read(_tuner, buffer.data(), buffer.size(), &data.length, &overflowed);
    if (result != QVN_DVB_OK) {
        return std::unexpected(error_of(result));
    }
    data.overflowed = overflowed != 0;
    return data;
}

void KernelTuner::stop()
{
    if (present()) {
        qvn_tuner_stop(_tuner);
    }
}

}  // namespace qvn
