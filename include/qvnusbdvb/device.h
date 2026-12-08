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
 * Runs the probe of the claiming driver on each interface and waits until its extensions have
 * initialised. qvn_kernel_start must have run.
 *
 * @param transport The device, which must outlive the binding.
 * @param description Its descriptors.
 * @return The bound device, or NULL when no driver claims it or every probe refused it.
 */
struct qvn_device *qvn_device_bind(struct qvn_usb_transport *transport, const struct qvn_usb_description *description);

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
