/* SPDX-License-Identifier: GPL-2.0-only */
/* Kernel devices made from descriptions, and the driver that claims one. Kernel side only. */

#ifndef QVN_USB_CORE_H
#define QVN_USB_CORE_H

#include <qvnusbdvb/usb.h>

/** A kernel device with its interfaces. */
struct qvn_usb_node;

/**
 * Makes a device over a transport, as a host controller would after enumeration.
 *
 * @param transport The transport, which must outlive the device.
 * @param description The descriptors, within the limits of qvnusbdvb/usb.h.
 * @return The device, or NULL when memory runs out.
 */
struct qvn_usb_node *qvn_usb_node_create(struct qvn_usb_transport *transport, const struct qvn_usb_description *description);

/**
 * @param node The node.
 * @return The usb_device of a node.
 */
struct usb_device *qvn_usb_node_device(struct qvn_usb_node *node);

/**
 * @param node The node.
 * @param index The position, from zero.
 * @return The interface at an index, or NULL past the last one.
 */
struct usb_interface *qvn_usb_node_interface(struct qvn_usb_node *node, int index);

/**
 * Releases a node once no driver and no URB refers to it.
 *
 * @param node The node, or NULL.
 */
void qvn_usb_node_destroy(struct qvn_usb_node *node);

/**
 * @param vendor The USB vendor identifier.
 * @param product The USB product identifier.
 * @param candidate Which claiming driver, from zero, in the order qvn_usb_driver_for names the first.
 * @param match Receives the table entry that matched, unless NULL.
 * @return The registered driver that claims the device, or NULL.
 */
const struct usb_driver *qvn_usb_match(uint16_t vendor, uint16_t product, int candidate, const struct usb_device_id **match);

#endif
