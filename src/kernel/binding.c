/* SPDX-License-Identifier: GPL-2.0-only */
/* What the USB core does when a device appears and leaves. */

#include <qvnusbdvb/device.h>

#include "usb_core.h"

struct qvn_device {
	/* The device as the USB core of the kernel side holds it. */
	struct qvn_usb_node *node;
	/* The hosted driver that claimed it. */
	const struct usb_driver *driver;
	/* The interfaces whose probe accepted the device. */
	struct usb_interface *bound[QVN_USB_MAX_INTERFACES];
	/* How many interfaces are bound. */
	int bound_count;
};

struct qvn_device *
qvn_device_bind(struct qvn_usb_transport *transport, const struct qvn_usb_description *description, int candidate)
{
	const struct usb_device_id *id = nullptr;
	const struct usb_driver *driver = qvn_usb_match(description->vendor, description->product, candidate, &id);
	struct usb_interface *intf;
	struct qvn_device *device;
	int i;

	if (driver == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no hosted driver claims %04x:%04x\n", description->vendor,
		    description->product);
		return (nullptr);
	}
	device = kzalloc(sizeof(*device), GFP_KERNEL);
	if (device == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory to bind the device\n");
		return (nullptr);
	}
	device->driver = driver;
	device->node = qvn_usb_node_create(transport, description);
	if (device->node == nullptr) {
		kfree(device);
		return (nullptr);
	}
	for (i = 0; (intf = qvn_usb_node_interface(device->node, i)) != nullptr; i++) {
		int error = driver->probe(intf, id);

		if (error == 0)
			device->bound[device->bound_count++] = intf;
		else
			printk(KERN_INFO "qvnusbdvb: %s refused interface %d with %d\n", driver->name, i, error);
	}
	/* em28xx initialises its DVB extension from a work queue. */
	flush_scheduled_work();
	if (device->bound_count == 0) {
		printk(KERN_ERR "qvnusbdvb: %s accepted no interface of %04x:%04x\n", driver->name, description->vendor,
		    description->product);
		qvn_usb_node_destroy(device->node);
		kfree(device);
		return (nullptr);
	}
	return (device);
}

const char *
qvn_device_driver(const struct qvn_device *device)
{
	return (device->driver->name);
}

void
qvn_device_unbind(struct qvn_device *device)
{
	int i;

	if (device == nullptr)
		return;
	printk(KERN_DEBUG "qvnusbdvb: %s releases %d interfaces\n", device->driver->name, device->bound_count);
	for (i = 0; i < device->bound_count; i++)
		device->driver->disconnect(device->bound[i]);
	flush_scheduled_work();
	qvn_usb_node_destroy(device->node);
	kfree(device);
}
