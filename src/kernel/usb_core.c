/* SPDX-License-Identifier: GPL-2.0-only AND BSD-2-Clause */
/*
 * The Linux USB calls the hosted drivers make, over a transport.
 *
 * usb_register, usb_deregister and the URB, endpoint, interface data, pipe and error helpers are taken or
 * adapted from kernel/linux_usb.c of webcamd, Copyright (c) 2009-2021 Hans Petter Selasky, under the two clause
 * BSD licence reproduced in LICENSES/webcamd.txt. The rest is new.
 */

#include <qvnusbdvb/kernel.h>

#include "usb_core.h"

/* The layout of a BSD LIST_HEAD, whose macro name Linux's list.h takes over. */
static struct {
	struct usb_driver *lh_first;
} qvn_usb_drivers;

/* What a URB needs from the transport; kept in hcpriv from its first submission to its release. */
struct qvn_urb {
	struct qvn_usb_transfer *transfer;
	struct qvn_usb_iso_packet *packets;
};

/* A device made for one transport, with its interfaces, settings and endpoints in one block. */
struct qvn_usb_node {
	struct usb_device device;
	struct usb_config config;
	struct usb_interface interfaces[QVN_USB_MAX_INTERFACES];
	struct usb_host_interface settings[QVN_USB_MAX_ALTERNATES];
	struct usb_host_endpoint endpoints[QVN_USB_MAX_ALTERNATES][QVN_USB_MAX_ENDPOINTS];
	char manufacturer[64];
	char product[64];
};

/*
 * Releases webcamd's global lock, however deep the caller holds it, around a call that waits for another
 * thread. atomic_drop keeps one level and may only run in the owner, because its count is global.
 */
static uint32_t
qvn_release_lock(void)
{
	uint32_t held;

	atomic_lock();
	held = atomic_drop();
	atomic_unlock();
	return (held);
}

static void
qvn_retake_lock(uint32_t held)
{
	atomic_lock();
	atomic_pickup(held);
	atomic_unlock();
}

static struct qvn_usb_transport *
qvn_transport_of(struct usb_device *dev)
{
	return ((struct qvn_usb_transport *)dev->bsd_udev);
}

static uint8_t
qvn_kernel_speed(enum qvn_usb_speed speed)
{
	switch (speed) {
	case QVN_USB_SPEED_LOW:
		return (USB_SPEED_LOW);
	case QVN_USB_SPEED_FULL:
		return (USB_SPEED_FULL);
	case QVN_USB_SPEED_HIGH:
		return (USB_SPEED_HIGH);
	case QVN_USB_SPEED_SUPER:
		return (USB_SPEED_SUPER);
	case QVN_USB_SPEED_UNKNOWN:
		break;
	}
	return (USB_SPEED_UNKNOWN);
}

/* Within the limits, and with the settings of one interface next to each other. */
static int
qvn_usb_description_fits(const struct qvn_usb_description *description)
{
	uint32_t seen = 0;
	int i;

	if (description->alternate_count > QVN_USB_MAX_ALTERNATES)
		return (0);
	for (i = 0; i < description->alternate_count; i++) {
		const struct qvn_usb_alternate *setting = &description->alternates[i];

		if (setting->interface_number >= QVN_USB_MAX_INTERFACES || setting->endpoint_count > QVN_USB_MAX_ENDPOINTS)
			return (0);
		if (i == 0 || setting->interface_number != description->alternates[i - 1].interface_number) {
			if (seen & (1U << setting->interface_number))
				return (0);
			seen |= 1U << setting->interface_number;
		}
	}
	return (1);
}

struct qvn_usb_node *
qvn_usb_node_create(struct qvn_usb_transport *transport, const struct qvn_usb_description *description)
{
	struct qvn_usb_node *node;
	int i;
	int e;

	if (!qvn_usb_description_fits(description)) {
		printk(KERN_ERR "qvnusbdvb: the description of the device cannot be used\n");
		return (NULL);
	}
	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (node == NULL)
		return (NULL);
	node->device.bsd_udev = (struct libusb20_device *)transport;
	node->device.speed = qvn_kernel_speed(description->speed);
	node->device.devnum = 1;
	node->device.descriptor.idVendor = description->vendor;
	node->device.descriptor.idProduct = description->product;
	node->device.descriptor.bcdDevice = description->release;
	node->device.descriptor.bDeviceClass = description->device_class;
	strlcpy(node->manufacturer, description->manufacturer, sizeof(node->manufacturer));
	strlcpy(node->product, description->product_name, sizeof(node->product));
	node->device.manufacturer = node->manufacturer;
	node->device.product = node->product;
	node->device.config = &node->config;
	node->device.actconfig = &node->config;
	dev_set_name(&node->device.dev, "qvn-usb");

	for (i = 0; i < description->alternate_count; i++) {
		const struct qvn_usb_alternate *from = &description->alternates[i];
		struct usb_interface *intf = &node->interfaces[from->interface_number];
		struct usb_host_interface *setting = &node->settings[i];

		if (intf->num_altsetting == 0) {
			intf->usb_dev = &node->device;
			intf->dev.parent = &node->device.dev;
			dev_set_name(&intf->dev, "qvn-usb:1.%u", from->interface_number);
			intf->altsetting = setting;
			intf->cur_altsetting = setting;
			node->config.interface[node->config.desc.bNumInterfaces++] = intf;
		}
		intf->num_altsetting++;
		setting->desc.bInterfaceNumber = from->interface_number;
		setting->desc.bAlternateSetting = from->alternate;
		setting->desc.bInterfaceClass = from->interface_class;
		setting->desc.bInterfaceSubClass = from->interface_subclass;
		setting->desc.bInterfaceProtocol = from->interface_protocol;
		setting->desc.bNumEndpoints = from->endpoint_count;
		setting->endpoint = node->endpoints[i];
		for (e = 0; e < from->endpoint_count; e++) {
			struct usb_endpoint_descriptor *to = &node->endpoints[i][e].desc;

			to->bLength = USB_DT_ENDPOINT_SIZE;
			to->bEndpointAddress = from->endpoints[e].address;
			to->bmAttributes = from->endpoints[e].attributes;
			to->wMaxPacketSize = from->endpoints[e].max_packet_size;
			to->bInterval = from->endpoints[e].interval;
		}
	}
	return (node);
}

struct usb_device *
qvn_usb_node_device(struct qvn_usb_node *node)
{
	return (&node->device);
}

struct usb_interface *
qvn_usb_node_interface(struct qvn_usb_node *node, int index)
{
	return (index < node->config.desc.bNumInterfaces ? node->config.interface[index] : NULL);
}

void
qvn_usb_node_destroy(struct qvn_usb_node *node)
{
	kfree(node);
}

/* The last entry of a driver's table that names the identifier, or NULL. */
static const struct usb_device_id *
qvn_usb_claim(const struct usb_driver *driver, uint16_t vendor, uint16_t product)
{
	const struct usb_device_id *id, *claim = NULL;

	/* A table ends with an entry that asks to match nothing. */
	for (id = driver->id_table; id != NULL && id->match_flags != 0; id++) {
		if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE) == USB_DEVICE_ID_MATCH_DEVICE &&
		    id->idVendor == vendor && id->idProduct == product)
			claim = id;
	}
	return (claim);
}

const struct usb_driver *
qvn_usb_match(uint16_t vendor, uint16_t product, int candidate, const struct usb_device_id **match)
{
	const struct usb_driver *driver;
	const struct usb_driver *found = NULL;
	int claiming = 0;

	atomic_lock();
	LIST_FOREACH(driver, &qvn_usb_drivers, linux_driver_list) {
		if (qvn_usb_claim(driver, vendor, product) != NULL)
			claiming++;
	}
	/* Registration adds at the head, so the driver registered first is the last and comes first here. */
	LIST_FOREACH(driver, &qvn_usb_drivers, linux_driver_list) {
		const struct usb_device_id *claim = qvn_usb_claim(driver, vendor, product);

		if (claim != NULL && --claiming == candidate) {
			found = driver;
			if (match != NULL)
				*match = claim;
		}
	}
	atomic_unlock();
	return (found);
}

int
qvn_usb_candidates(uint16_t vendor, uint16_t product)
{
	int candidates = 0;

	while (qvn_usb_match(vendor, product, candidates, NULL) != NULL)
		candidates++;
	return (candidates);
}

int
usb_register(struct usb_driver *drv)
{
	atomic_lock();
	LIST_INSERT_HEAD(&qvn_usb_drivers, drv, linux_driver_list);
	atomic_unlock();
	return (0);
}

int
usb_deregister(struct usb_driver *drv)
{
	atomic_lock();
	LIST_REMOVE(drv, linux_driver_list);
	atomic_unlock();
	return (0);
}

const char *
qvn_usb_driver_for(uint16_t vendor, uint16_t product)
{
	const struct usb_driver *driver = qvn_usb_match(vendor, product, 0, NULL);

	return (driver == NULL ? NULL : driver->name);
}

int
qvn_usb_supported(size_t index, struct qvn_supported_device *device)
{
	const struct usb_driver *driver;
	const struct usb_device_id *id;
	size_t seen = 0;
	int found = 0;

	atomic_lock();
	LIST_FOREACH(driver, &qvn_usb_drivers, linux_driver_list) {
		/* A table ends with an entry that asks to match nothing; only a whole device is listed. */
		for (id = driver->id_table; !found && id != NULL && id->match_flags != 0; id++) {
			if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE) != USB_DEVICE_ID_MATCH_DEVICE)
				continue;
			if (seen++ == index) {
				device->vendor = id->idVendor;
				device->product = id->idProduct;
				device->driver = driver->name;
				found = 1;
			}
		}
		if (found)
			break;
	}
	atomic_unlock();
	return (found);
}
/* The errno a call answers when it cannot be carried out. */
static int
qvn_errno_of_call(enum qvn_usb_status status)
{
	switch (status) {
	case QVN_USB_OK:
		return (0);
	case QVN_USB_TIMED_OUT:
		return (-ETIMEDOUT);
	case QVN_USB_STALLED:
		return (-EPIPE);
	case QVN_USB_DISCONNECTED:
		return (-ENODEV);
	case QVN_USB_CANCELLED:
		return (-ECONNRESET);
	case QVN_USB_OVERFLOW:
		return (-EOVERFLOW);
	case QVN_USB_FAILED:
		return (-EPROTO);
	case QVN_USB_BUSY:
		return (-EBUSY);
	case QVN_USB_REFUSED:
		return (-EPERM);
	}
	return (-EPROTO);
}

/* The status a completed URB carries, as Linux host controllers set it. */
static int
qvn_errno_of_completion(enum qvn_usb_status status, int killed)
{
	if (status == QVN_USB_DISCONNECTED)
		return (-ESHUTDOWN);
	if (status == QVN_USB_CANCELLED)
		return (killed ? -ENOENT : -ECONNRESET);
	return (qvn_errno_of_call(status));
}

/* Frees a URB when its last reference leaves, with its buffer when the driver asked so. */
static void
urb_destroy(struct kref *kref)
{
	struct urb *urb = container_of(kref, struct urb, kref);
	struct qvn_urb *state = urb->hcpriv;

	if (state != NULL) {
		qvn_usb_transfer_destroy(state->transfer);
		kfree(state->packets);
		kfree(state);
	}
	if (urb->transfer_flags & URB_FREE_BUFFER)
		kfree(urb->transfer_buffer);
	free(urb);
}

struct urb *
usb_alloc_urb(uint16_t iso_packets, uint16_t mem_flags)
{
	struct urb *urb;
	size_t size = sizeof(*urb) + (iso_packets * sizeof(urb->iso_frame_desc[0]));

	urb = calloc(1, size);
	if (urb != NULL) {
		kref_init(&urb->kref);
		INIT_LIST_HEAD(&urb->anchor_list);
		urb->number_of_packets = iso_packets;
	}
	return (urb);
}

void
usb_free_urb(struct urb *urb)
{
	if (urb != NULL)
		kref_put(&urb->kref, urb_destroy);
}

struct usb_device *
usb_get_dev(struct usb_device *dev)
{
	if (dev != NULL)
		get_device(&dev->dev);
	return (dev);
}

void
usb_put_dev(struct usb_device *dev)
{
	if (dev != NULL)
		put_device(&dev->dev);
}

void *
usb_get_intfdata(struct usb_interface *intf)
{
	return (intf->bsd_priv_sc);
}

void
usb_set_intfdata(struct usb_interface *intf, void *data)
{
	intf->bsd_priv_sc = data;
}

int
usb_endpoint_dir_in(const struct usb_endpoint_descriptor *epd)
{
	return ((epd->bEndpointAddress & USB_ENDPOINT_DIR_MASK) == USB_DIR_IN);
}

int
usb_endpoint_xfer_bulk(const struct usb_endpoint_descriptor *epd)
{
	return ((epd->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_BULK);
}

int
usb_endpoint_xfer_isoc(const struct usb_endpoint_descriptor *epd)
{
	return ((epd->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_ISOC);
}

void
usb_fill_bulk_urb(struct urb *urb, struct usb_device *dev, unsigned int pipe, void *transfer_buffer,
    int buffer_length, usb_complete_t complete_fn, void *context)
{
	urb->dev = dev;
	urb->pipe = pipe;
	urb->transfer_buffer = transfer_buffer;
	urb->transfer_buffer_length = buffer_length;
	urb->complete = complete_fn;
	urb->context = context;
}

void
usb_fill_int_urb(struct urb *urb, struct usb_device *dev, unsigned int pipe, void *transfer_buffer,
    int buffer_length, usb_complete_t complete_fn, void *context, int interval)
{
	usb_fill_bulk_urb(urb, dev, pipe, transfer_buffer, buffer_length, complete_fn, context);
	if (dev->speed == USB_SPEED_HIGH || dev->speed == USB_SPEED_SUPER || dev->speed == USB_SPEED_VARIABLE) {
		/* As Linux: the exponent is kept within 1 to 16, so the shift is defined. */
		interval = interval < 1 ? 1 : (interval > 16 ? 16 : interval);
		urb->interval = 1 << (interval - 1);
	} else
		urb->interval = interval;
	urb->start_frame = -1;
}

uint8_t
usb_pipetype(unsigned int pipe)
{
	return ((pipe >> 30) & 3);
}

unsigned int
usb_create_host_endpoint(struct usb_device *dev, uint8_t type, uint8_t ep)
{
	return (((unsigned int)type << 30) | ((ep & 0xFF) << 15) | ((dev->devnum & 0x7F) << 8) | (ep & USB_DIR_IN));
}

int
usb_translate_errors(int error_code)
{
	switch (error_code) {
	case 0:
	case -ENOMEM:
	case -ENODEV:
	case -EOPNOTSUPP:
		return (error_code);
	default:
		return (-EIO);
	}
}

/* Runs on the completion thread of the transport. */
static void
qvn_urb_done(void *context, enum qvn_usb_status status, uint32_t actual_length)
{
	struct urb *urb = context;
	struct qvn_urb *state = urb->hcpriv;
	int killed;
	int i;

	atomic_lock();
	killed = urb->reject != 0;
	atomic_unlock();

	urb->actual_length = actual_length;
	urb->error_count = 0;
	for (i = 0; i < urb->number_of_packets; i++) {
		urb->iso_frame_desc[i].actual_length = state->packets[i].actual_length;
		urb->iso_frame_desc[i].status = qvn_errno_of_completion(state->packets[i].status, killed);
		if (urb->iso_frame_desc[i].status != 0)
			urb->error_count++;
	}
	urb->status = qvn_errno_of_completion(status, killed);
	if (urb->status == 0 && (urb->transfer_flags & URB_SHORT_NOT_OK) && (urb->pipe & USB_DIR_IN) &&
	    actual_length < urb->transfer_buffer_length)
		urb->status = -EREMOTEIO;
	urb->complete(urb);
	/* The reference taken at submission. */
	kref_put(&urb->kref, urb_destroy);
}

int
usb_submit_urb(struct urb *urb, uint16_t mem_flags)
{
	struct qvn_usb_request request = {};
	struct qvn_urb *state;
	enum qvn_usb_status status;
	int i;

	if (urb == NULL || urb->dev == NULL || urb->complete == NULL)
		return (-EINVAL);
	if (qvn_transport_of(urb->dev) == NULL)
		return (-ENODEV);

	switch (usb_pipetype(urb->pipe)) {
	case PIPE_CONTROL:
		if (urb->setup_packet == NULL)
			return (-EINVAL);
		/* As Linux: the data stage is the buffer, which the transport sizes from the setup. */
		if ((uint32_t)(urb->setup_packet[6] | (urb->setup_packet[7] << 8)) != (uint32_t)urb->transfer_buffer_length)
			return (-EBADR);
		request.type = QVN_USB_CONTROL;
		memcpy(request.setup, urb->setup_packet, sizeof(request.setup));
		break;
	case PIPE_BULK:
		request.type = QVN_USB_BULK;
		request.endpoint = usb_pipeendpoint(urb->pipe) | (urb->pipe & USB_DIR_IN);
		break;
	case PIPE_ISOCHRONOUS:
		request.type = QVN_USB_ISOCHRONOUS;
		request.endpoint = usb_pipeendpoint(urb->pipe) | (urb->pipe & USB_DIR_IN);
		break;
	case PIPE_INTERRUPT:
		printk(KERN_ERR "qvnusbdvb: interrupt URBs are not carried\n");
		return (-ENOSYS);
	}

	state = urb->hcpriv;
	if (state == NULL) {
		state = kzalloc(sizeof(*state), GFP_KERNEL);
		if (state == NULL)
			return (-ENOMEM);
		state->transfer = qvn_usb_transfer_create();
		state->packets = kzalloc(sizeof(state->packets[0]) * (urb->number_of_packets + 1), GFP_KERNEL);
		if (state->transfer == NULL || state->packets == NULL) {
			qvn_usb_transfer_destroy(state->transfer);
			kfree(state->packets);
			kfree(state);
			return (-ENOMEM);
		}
		urb->hcpriv = state;
	}
	for (i = 0; i < urb->number_of_packets; i++) {
		state->packets[i].offset = urb->iso_frame_desc[i].offset;
		state->packets[i].length = urb->iso_frame_desc[i].length;
		state->packets[i].actual_length = 0;
		state->packets[i].status = QVN_USB_OK;
	}
	request.buffer = urb->transfer_buffer;
	request.length = urb->transfer_buffer_length;
	request.packets = state->packets;
	request.packet_count = urb->number_of_packets;

	urb->status = -EINPROGRESS;
	kref_get(&urb->kref);
	status = qvn_usb_submit(qvn_transport_of(urb->dev), state->transfer, &request, 0, qvn_urb_done, urb);
	if (status != QVN_USB_OK) {
		urb->status = qvn_errno_of_call(status);
		kref_put(&urb->kref, urb_destroy);
		return (qvn_errno_of_call(status));
	}
	return (0);
}

void
usb_kill_urb(struct urb *urb)
{
	struct qvn_urb *state;
	uint32_t held;

	if (urb == NULL || urb->dev == NULL || urb->hcpriv == NULL)
		return;
	state = urb->hcpriv;
	atomic_lock();
	urb->reject++;
	atomic_unlock();
	/* The completion being waited for takes the lock that spin_lock maps to. */
	held = qvn_release_lock();
	qvn_usb_kill(qvn_transport_of(urb->dev), state->transfer);
	qvn_retake_lock(held);
	atomic_lock();
	urb->reject--;
	atomic_unlock();
}

int
usb_control_msg(struct usb_device *dev, unsigned int pipe, uint8_t request, uint8_t requesttype, uint16_t value,
    uint16_t index, void *data, uint16_t size, uint32_t timeout)
{
	const uint8_t setup[8] = {
		requesttype, request, value & 0xFF, value >> 8, index & 0xFF, index >> 8, size & 0xFF, size >> 8,
	};
	enum qvn_usb_status status;
	uint32_t actual = 0;
	uint32_t held;

	if (qvn_transport_of(dev) == NULL)
		return (-ENODEV);
	held = qvn_release_lock();
	status = qvn_usb_control(qvn_transport_of(dev), setup, data, size, timeout, &actual);
	qvn_retake_lock(held);
	return (status == QVN_USB_OK ? (int)actual : qvn_errno_of_call(status));
}

int
usb_set_interface(struct usb_device *dev, uint8_t ifnum, uint8_t alternate)
{
	enum qvn_usb_status status;
	uint32_t held;

	if (qvn_transport_of(dev) == NULL)
		return (-ENODEV);
	held = qvn_release_lock();
	status = qvn_usb_set_interface(qvn_transport_of(dev), ifnum, alternate);
	qvn_retake_lock(held);
	return (qvn_errno_of_call(status));
}

int
usb_clear_halt(struct usb_device *dev, unsigned int pipe)
{
	enum qvn_usb_status status;
	uint32_t held;

	if (qvn_transport_of(dev) == NULL)
		return (-ENODEV);
	held = qvn_release_lock();
	status = qvn_usb_clear_halt(qvn_transport_of(dev), usb_pipeendpoint(pipe) | (pipe & USB_DIR_IN));
	qvn_retake_lock(held);
	return (qvn_errno_of_call(status));
}

void
usb_fill_control_urb(struct urb *urb, struct usb_device *dev, unsigned int pipe, unsigned char *setup_packet,
    void *transfer_buffer, int buffer_length, usb_complete_t complete_fn, void *context)
{
	usb_fill_bulk_urb(urb, dev, pipe, transfer_buffer, buffer_length, complete_fn, context);
	urb->setup_packet = setup_packet;
}

/* What a synchronous bulk transfer waits on. */
struct qvn_bulk_wait {
	struct completion done;
	enum qvn_usb_status status;
	uint32_t actual;
};

static void
qvn_bulk_done(void *context, enum qvn_usb_status status, uint32_t actual_length)
{
	struct qvn_bulk_wait *wait = context;

	wait->status = status;
	wait->actual = actual_length;
	complete(&wait->done);
}

int
usb_bulk_msg(struct usb_device *dev, unsigned int pipe, void *data, int len, int *actual_length, int timeout)
{
	struct qvn_usb_request request = {};
	struct qvn_usb_transfer *transfer;
	struct qvn_bulk_wait wait = {};
	enum qvn_usb_status status;
	uint32_t held;

	if (actual_length != NULL)
		*actual_length = 0;
	if (qvn_transport_of(dev) == NULL)
		return (-ENODEV);
	if (len < 0 || timeout < 0)
		return (-EINVAL);
	if (usb_pipetype(pipe) != PIPE_BULK) {
		printk(KERN_ERR "qvnusbdvb: only bulk endpoints are carried by usb_bulk_msg\n");
		return (-ENOSYS);
	}
	transfer = qvn_usb_transfer_create();
	if (transfer == NULL)
		return (-ENOMEM);
	request.type = QVN_USB_BULK;
	request.endpoint = usb_pipeendpoint(pipe) | (pipe & USB_DIR_IN);
	request.buffer = data;
	request.length = len;
	init_completion(&wait.done);

	held = qvn_release_lock();
	status = qvn_usb_submit(qvn_transport_of(dev), transfer, &request, timeout, qvn_bulk_done, &wait);
	if (status == QVN_USB_OK) {
		wait_for_completion(&wait.done);
		status = wait.status;
	}
	qvn_retake_lock(held);

	qvn_usb_transfer_destroy(transfer);
	if (actual_length != NULL)
		*actual_length = wait.actual;
	return (qvn_errno_of_call(status));
}

struct usb_host_interface *
usb_altnum_to_altsetting(const struct usb_interface *intf, uint8_t alt_index)
{
	int i;

	for (i = 0; i < intf->num_altsetting; i++) {
		if (intf->altsetting[i].desc.bAlternateSetting == alt_index)
			return (&intf->altsetting[i]);
	}
	return (NULL);
}

struct usb_interface *
usb_ifnum_to_if(struct usb_device *dev, uint8_t iface_no)
{
	int i;

	for (i = 0; i < dev->actconfig->desc.bNumInterfaces; i++) {
		struct usb_interface *intf = dev->actconfig->interface[i];

		if (intf->altsetting[0].desc.bInterfaceNumber == iface_no)
			return (intf);
	}
	return (NULL);
}

int
usb_endpoint_maxp(const struct usb_endpoint_descriptor *epd)
{
	return (le16_to_cpu(epd->wMaxPacketSize) & 0x7FF);
}

int
usb_endpoint_xfer_int(const struct usb_endpoint_descriptor *epd)
{
	return ((epd->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_INT);
}

struct usb_host_endpoint *
usb_pipe_endpoint(struct usb_device *dev, unsigned int pipe)
{
	const uint8_t address = usb_pipeendpoint(pipe) | (pipe & USB_DIR_IN);
	int i;
	int e;

	for (i = 0; i < dev->actconfig->desc.bNumInterfaces; i++) {
		struct usb_host_interface *setting = dev->actconfig->interface[i]->cur_altsetting;

		for (e = 0; e < setting->desc.bNumEndpoints; e++) {
			if (setting->endpoint[e].desc.bEndpointAddress == address)
				return (&setting->endpoint[e]);
		}
	}
	return (NULL);
}

int
usb_make_path(struct usb_device *dev, char *buf, size_t size)
{
	const int length = snprintf(buf, size, "usb-qvn-%d", dev->devnum);

	return (length < (int)size ? length : -1);
}

int
usb_reset_configuration(struct usb_device *dev)
{
	int i;

	for (i = 0; i < dev->actconfig->desc.bNumInterfaces; i++) {
		struct usb_interface *intf = dev->actconfig->interface[i];
		const int error = usb_set_interface(dev, intf->altsetting[0].desc.bInterfaceNumber, 0);

		if (error != 0)
			return (error);
	}
	return (0);
}

/* The descriptor is UTF-16; anything outside ASCII reads as a question mark, as in Linux. */
int
usb_string(struct usb_device *dev, int index, char *buf, size_t size)
{
	uint8_t descriptor[255];
	int length;
	size_t out = 0;
	int i;

	if (buf == NULL || size == 0 || index <= 0 || index > 255)
		return (-EINVAL);
	buf[0] = 0;
	length = usb_control_msg(dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_DIR_IN,
	    (USB_DT_STRING << 8) | index, 0x0409, descriptor, sizeof(descriptor), 1000);
	if (length < 0)
		return (length);
	if (length < 2 || descriptor[1] != USB_DT_STRING)
		return (-EINVAL);
	if (descriptor[0] < length)
		length = descriptor[0];
	for (i = 2; i + 1 < length && out + 1 < size; i += 2)
		buf[out++] = descriptor[i + 1] != 0 || descriptor[i] > 0x7F ? '?' : (char)descriptor[i];
	buf[out] = 0;
	return ((int)out);
}

void *
usb_buffer_alloc(struct usb_device *dev, uint32_t size, uint16_t mem_flags, dma_addr_t *dma_addr)
{
	if (dma_addr != NULL)
		*dma_addr = 0;
	return (kzalloc(size, mem_flags));
}

void
usb_buffer_free(struct usb_device *dev, uint32_t size, void *addr, dma_addr_t dma_addr)
{
	kfree(addr);
}
