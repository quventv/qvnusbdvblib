/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * Handing a USB device to the hosted driver that claims it, and taking it back.
 */

#ifndef QVNUSBDVB_DEVICE_H
#define QVNUSBDVB_DEVICE_H

#include <qvnusbdvb/usb.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A device a driver holds. */
struct qvn_device;

/**
 * @param vendor The USB vendor identifier.
 * @param product The USB product identifier.
 * @return How many hosted drivers claim the identifier.
 */
int qvn_usb_candidates(uint16_t vendor, uint16_t product);

/**
 * Runs the probe of one claiming driver on each interface and waits until its extensions have
 * initialised. qvn_kernel_start must have run.
 *
 * @param transport The device, which must outlive the binding.
 * @param description Its descriptors.
 * @param candidate Which claiming driver, from zero, the one qvn_usb_driver_for names.
 * @return The bound device, or NULL when there is no such driver or every probe refused the device.
 */
struct qvn_device *qvn_device_bind(struct qvn_usb_transport *transport, const struct qvn_usb_description *description,
    int candidate);

/**
 * @param device The binding.
 * @return The name of the driver the device is bound to.
 */
const char *qvn_device_driver(const struct qvn_device *device);

/**
 * Runs the driver's disconnect, as when the device is unplugged, and releases the binding. Every tuner
 * opened on the device must be closed first.
 *
 * @param device The binding, or NULL.
 */
void qvn_device_unbind(struct qvn_device *device);

#ifdef __cplusplus
}
#endif

#endif
