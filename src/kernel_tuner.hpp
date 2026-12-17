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

    /// Closes the tuner and unbinds the device, unless that is done already.
    ~KernelTuner() override;

    /// @inheritdoc
    [[nodiscard]] std::string name() const override { return _name; }
    /// @inheritdoc
    [[nodiscard]] std::vector<bridge::Delivery> deliveries() const override { return _deliveries; }
    /// @inheritdoc
    [[nodiscard]] bridge::Capabilities capabilities() const override { return _capabilities; }
    /// @return False once the device is gone, after releasing it.
    [[nodiscard]] bool present() override;
    /// @inheritdoc
    [[nodiscard]] std::expected<void, bridge::TunerError> tune(const bridge::TuneRequest& request) override;
    /// @inheritdoc
    [[nodiscard]] std::expected<bridge::Signal, bridge::TunerError> signal() override;
    /// @inheritdoc
    [[nodiscard]] bridge::Measures measures() override;
    /// @inheritdoc
    [[nodiscard]] std::expected<bridge::TunerData, bridge::TunerError> read(std::span<std::uint8_t> buffer) override;
    /// @inheritdoc
    void stop() override;

private:
    /// @param log Where failures are written.
    /// @param transport The device.
    /// @param device The device the drivers are bound to.
    /// @param tuner The tuner the drivers opened.
    /// @param deliveries The systems the tuner receives.
    /// @param capabilities What the tuner and the device say of themselves.
    KernelTuner(const Log& log, UsbTransport& transport, qvn_device* device, qvn_tuner* tuner,
                std::vector<bridge::Delivery> deliveries, bridge::Capabilities capabilities);

    /// Closes the tuner and unbinds the device.
    void release() noexcept;
    /// Starts the tuning of a request on the driver.
    /// @param request What to tune.
    /// @return What the drivers answered.
    [[nodiscard]] qvn_dvb_result start(const bridge::TuneRequest& request) const;

    /// Where failures are written.
    const Log& _log;
    /// The device.
    UsbTransport& _transport;
    /// The device the drivers are bound to, or null once released.
    qvn_device* _device;
    /// The tuner the drivers opened, or null once released.
    qvn_tuner* _tuner;
    /// The name the frontend gives itself.
    std::string _name;
    /// The systems the tuner receives.
    std::vector<bridge::Delivery> _deliveries;
    /// What the tuner and the device say of themselves.
    bridge::Capabilities _capabilities;
};

}  // namespace qvn
