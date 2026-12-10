// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The tuner of a device bound to the hosted drivers.

#pragma once

#include "bridge/tuner.hpp"
#include "usb/transport.hpp"

#include <qvnusbdvb/device.h>
#include <qvnusbdvb/dvb.h>

#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace qvn {

/// Binds the device behind a transport and serves the first frontend of the first claiming driver that
/// receives a terrestrial or a cable system. On removal it closes the tuner and
/// runs the driver's disconnect; the object then answers TunerError::removed for good.
class KernelTuner final : public bridge::Tuner {
public:
    /// Describes the device, binds it and opens its tuner. qvn_kernel_start must have run.
    /// @param log Where failures are written. It must outlive the tuner.
    /// @param transport The device, which must outlive the tuner.
    /// @return The tuner, or why the device cannot be used.
    [[nodiscard]] static std::expected<std::unique_ptr<KernelTuner>, std::string> open(const Log& log, UsbTransport& transport);

    ~KernelTuner() override;

    [[nodiscard]] std::string name() const override { return _name; }
    [[nodiscard]] std::vector<bridge::Delivery> deliveries() const override { return _deliveries; }
    [[nodiscard]] bridge::Capabilities capabilities() const override { return _capabilities; }
    /// @return False once the device is gone, after releasing it.
    [[nodiscard]] bool present() override;
    [[nodiscard]] std::expected<void, bridge::TunerError> tune(const bridge::TuneRequest& request) override;
    [[nodiscard]] std::expected<bridge::Signal, bridge::TunerError> signal() override;
    [[nodiscard]] bridge::Measures measures() override;
    [[nodiscard]] std::expected<bridge::TunerData, bridge::TunerError> read(std::span<std::uint8_t> buffer) override;
    void stop() override;

private:
    KernelTuner(const Log& log, UsbTransport& transport, qvn_device* device, qvn_tuner* tuner,
                std::vector<bridge::Delivery> deliveries, bridge::Capabilities capabilities);

    void release() noexcept;

    const Log& _log;
    UsbTransport& _transport;
    qvn_device* _device;
    /// Starts the tuning of a request on the driver.
    [[nodiscard]] qvn_dvb_result start(const bridge::TuneRequest& request) const;

    qvn_tuner* _tuner;
    std::string _name;
    std::vector<bridge::Delivery> _deliveries;
    bridge::Capabilities _capabilities;
};

}  // namespace qvn
