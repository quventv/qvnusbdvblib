/* SPDX-License-Identifier: GPL-2.0-only AND BSD-2-Clause */
/*
 * The Linux USB calls the hosted drivers make, over a transport.
 *
 * usb_register, usb_deregister and the URB, endpoint, interface data, pipe and error helpers are taken or
 * adapted from kernel/linux_usb.c of webcamd, Copyright (c) 2009-2021 Hans Petter Selasky, under the two clause
 * BSD licence reproduced in LICENSES/webcamd.txt. The rest is new.
 */

#include <limits.h>
#include <stdckdint.h>

#include <qvnusbdvb/kernel.h>

#include "usb_core.h"

/* The device number every device made from a description takes. */
constexpr int QVN_DEVICE_NUMBER = 1;
/* Where a setup packet states the length of its data stage. */
constexpr int QVN_SETUP_LENGTH_OFFSET = 6;
/* Where a pipe keeps its type, endpoint and device number, as Linux encodes it. */
constexpr unsigned QVN_PIPE_TYPE_SHIFT = 30;
constexpr unsigned QVN_PIPE_ENDPOINT_SHIFT = 15;
constexpr unsigned QVN_PIPE_DEVICE_SHIFT = 8;
/* The bits of a device number on the bus. */
constexpr int QVN_DEVICE_NUMBER_MASK = 0x7F;
/* The bits of wMaxPacketSize that state the size of one transaction. */
constexpr int QVN_MAXP_MASK = 0x7FF;
/* The largest exponent of a high speed interval. */
constexpr int QVN_LONGEST_INTERVAL_EXPONENT = 16;
/* The language of a string descriptor, English as written in the United States. */
constexpr uint16_t QVN_LANGUAGE_EN_US = 0x0409;
/* How long reading a string descriptor may take, in milliseconds. */
constexpr uint32_t QVN_STRING_TIMEOUT_MS = 1000;
/* The longest string descriptor, which its length byte bounds. */
constexpr int QVN_DESCRIPTOR_BYTES = 255;

/* The layout of a BSD LIST_HEAD, whose macro name Linux's list.h takes over. */
static struct {
	struct usb_driver *lh_first;
} qvn_usb_drivers;

/* What a URB needs from the transport; kept in hcpriv from its allocation to its release. */
struct qvn_urb {
	/* The transfer the transport runs for the URB. */
	struct qvn_usb_transfer *transfer;
	/* The packets of an isochronous submission, as the transport takes them. */
	struct qvn_usb_iso_packet *packets;
	/* The packets the URB was made for, which bounds those a submission may name. */
	int capacity;
};

/* A device made for one transport, with its interfaces, settings and endpoints in one block. */
struct qvn_usb_node {
	/* The device as the drivers see it. */
	struct usb_device device;
	/* Its only configuration. */
	struct usb_config config;
	/* The interfaces, by number. */
	struct usb_interface interfaces[QVN_USB_MAX_INTERFACES];
	/* The settings of all interfaces, those of one interface together. */
	struct usb_host_interface settings[QVN_USB_MAX_ALTERNATES];
	/* The endpoints of each setting. */
	struct usb_host_endpoint endpoints[QVN_USB_MAX_ALTERNATES][QVN_USB_MAX_ENDPOINTS];
	/* The manufacturer string of the device. */
	char manufacturer[64];
	/* The product string of the device. */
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

/* Takes back the levels of the global lock that qvn_release_lock gave up. */
static void
qvn_retake_lock(uint32_t held)
{
	atomic_lock();
	atomic_pickup(held);
	atomic_unlock();
}

/* The transport a device was made for. */
static struct qvn_usb_transport *
qvn_transport_of(struct usb_device *dev)
{
	return ((struct qvn_usb_transport *)dev->bsd_udev);
}

/* The speed as the kernel side names it. */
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

static_assert(QVN_USB_MAX_INTERFACES <= 32, "the set of interfaces seen is a mask of 32 bits");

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
		return (nullptr);
	}
	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (node == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory for the device\n");
		return (nullptr);
	}
	node->device.bsd_udev = (struct libusb20_device *)transport;
	node->device.speed = qvn_kernel_speed(description->speed);
	node->device.devnum = QVN_DEVICE_NUMBER;
	/* A descriptor holds its numbers little endian, as the drivers read them. */
	node->device.descriptor.idVendor = cpu_to_le16(description->vendor);
	node->device.descriptor.idProduct = cpu_to_le16(description->product);
	node->device.descriptor.bcdDevice = cpu_to_le16(description->release);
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
			to->wMaxPacketSize = cpu_to_le16(from->endpoints[e].max_packet_size);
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
	return (index >= 0 && index < node->config.desc.bNumInterfaces ? node->config.interface[index] : nullptr);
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
	const struct usb_device_id *id, *claim = nullptr;

	/* A table ends with an entry that asks to match nothing. */
	for (id = driver->id_table; id != nullptr && id->match_flags != 0; id++) {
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
	const struct usb_driver *found = nullptr;
	int claiming = 0;

	atomic_lock();
	LIST_FOREACH(driver, &qvn_usb_drivers, linux_driver_list) {
		if (qvn_usb_claim(driver, vendor, product) != nullptr)
			claiming++;
	}
	/* Registration adds at the head, so the driver registered first is the last and comes first here. */
	LIST_FOREACH(driver, &qvn_usb_drivers, linux_driver_list) {
		const struct usb_device_id *claim = qvn_usb_claim(driver, vendor, product);

		if (claim != nullptr && --claiming == candidate) {
			found = driver;
			if (match != nullptr)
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

	while (qvn_usb_match(vendor, product, candidates, nullptr) != nullptr)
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
	const struct usb_driver *driver = qvn_usb_match(vendor, product, 0, nullptr);

	return (driver == nullptr ? nullptr : driver->name);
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
		for (id = driver->id_table; !found && id != nullptr && id->match_flags != 0; id++) {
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

	if (state != nullptr) {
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
	struct qvn_urb *state;
	struct urb *urb;
	size_t size;

	if (ckd_mul(&size, (size_t)iso_packets, sizeof(urb->iso_frame_desc[0])) || ckd_add(&size, size, sizeof(*urb)))
		return (nullptr);
	urb = calloc(1, size);
	state = kzalloc(sizeof(*state), GFP_KERNEL);
	if (urb == nullptr || state == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory for a URB\n");
		free(urb);
		kfree(state);
		return (nullptr);
	}
	kref_init(&urb->kref);
	INIT_LIST_HEAD(&urb->anchor_list);
	urb->number_of_packets = iso_packets;
	state->capacity = iso_packets;
	urb->hcpriv = state;
	return (urb);
}

void
usb_free_urb(struct urb *urb)
{
	if (urb != nullptr)
		kref_put(&urb->kref, urb_destroy);
}

struct usb_device *
usb_get_dev(struct usb_device *dev)
{
	if (dev != nullptr)
		get_device(&dev->dev);
	return (dev);
}

void
usb_put_dev(struct usb_device *dev)
{
	if (dev != nullptr)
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
		/* As Linux: the exponent is clamped, so the shift is defined. */
		interval = interval < 1 ? 1 : (interval > QVN_LONGEST_INTERVAL_EXPONENT ? QVN_LONGEST_INTERVAL_EXPONENT : interval);
		urb->interval = 1 << (interval - 1);
	} else
		urb->interval = interval;
	urb->start_frame = -1;
}

uint8_t
usb_pipetype(unsigned int pipe)
{
	return ((pipe >> QVN_PIPE_TYPE_SHIFT) & 3);
}

unsigned int
usb_create_host_endpoint(struct usb_device *dev, uint8_t type, uint8_t ep)
{
	return (((unsigned int)type << QVN_PIPE_TYPE_SHIFT) | ((unsigned int)ep << QVN_PIPE_ENDPOINT_SHIFT) |
	    ((dev->devnum & QVN_DEVICE_NUMBER_MASK) << QVN_PIPE_DEVICE_SHIFT) | (ep & USB_DIR_IN));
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

/* The transport state of a URB, completed at its first submission. */
static struct qvn_urb *
qvn_state_of(struct urb *urb)
{
	struct qvn_urb *state = urb->hcpriv;
	size_t bytes;

	/* An embedded URB holds what its first submission names. */
	if (state == nullptr) {
		state = kzalloc(sizeof(*state), GFP_KERNEL);
		if (state == nullptr)
			return (nullptr);
		state->capacity = urb->number_of_packets;
		urb->hcpriv = state;
	}
	if (state->transfer == nullptr)
		state->transfer = qvn_usb_transfer_create();
	/* One spare, so that a URB without packets holds an array. */
	if (state->packets == nullptr && !ckd_mul(&bytes, (size_t)state->capacity + 1, sizeof(*state->packets)))
		state->packets = kzalloc(bytes, GFP_KERNEL);
	return (state->transfer == nullptr || state->packets == nullptr ? nullptr : state);
}

int
usb_submit_urb(struct urb *urb, uint16_t mem_flags)
{
	struct qvn_usb_request request = {};
	struct qvn_urb *state;
	enum qvn_usb_status status;
	int i;

	if (urb == nullptr || urb->dev == nullptr || urb->complete == nullptr || urb->number_of_packets < 0)
		return (-EINVAL);
	/* As Linux: the length is unsigned, so one that passed a signed int reads as above INT_MAX. */
	if (urb->transfer_buffer_length > INT_MAX) {
		printk(KERN_ERR "qvnusbdvb: a URB names a length above INT_MAX and is refused\n");
		return (-EMSGSIZE);
	}
	if (qvn_transport_of(urb->dev) == nullptr)
		return (-ENODEV);

	switch (usb_pipetype(urb->pipe)) {
	case PIPE_CONTROL:
		if (urb->setup_packet == nullptr)
			return (-EINVAL);
		/* As Linux: the data stage is the buffer, which the transport sizes from the setup. */
		if ((uint32_t)(urb->setup_packet[QVN_SETUP_LENGTH_OFFSET] | (urb->setup_packet[QVN_SETUP_LENGTH_OFFSET + 1] << 8)) !=
		    (uint32_t)urb->transfer_buffer_length)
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

	state = qvn_state_of(urb);
	if (state == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory to submit a URB\n");
		return (-ENOMEM);
	}
	if (urb->number_of_packets > state->capacity) {
		printk(KERN_ERR "qvnusbdvb: a URB names more packets than it was made for\n");
		return (-EINVAL);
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
		const int error = qvn_errno_of_call(status);

		printk(KERN_DEBUG "qvnusbdvb: a URB was not accepted: %d\n", error);
		urb->status = error;
		kref_put(&urb->kref, urb_destroy);
		return (error);
	}
	return (0);
}

void
usb_kill_urb(struct urb *urb)
{
	struct qvn_urb *state;
	uint32_t held;

	if (urb == nullptr || urb->dev == nullptr || urb->hcpriv == nullptr)
		return;
	state = urb->hcpriv;
	/* A URB never submitted has nothing to cancel. */
	if (state->transfer == nullptr)
		return;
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

	if (qvn_transport_of(dev) == nullptr)
		return (-ENODEV);
	held = qvn_release_lock();
	status = qvn_usb_control(qvn_transport_of(dev), setup, data, size, timeout, &actual);
	qvn_retake_lock(held);
	return (status == QVN_USB_OK ? (int)actual : qvn_errno_of_call(status));
}

static void qvn_select_setting(struct usb_device *dev, uint8_t ifnum, uint8_t alternate);

int
usb_set_interface(struct usb_device *dev, uint8_t ifnum, uint8_t alternate)
{
	enum qvn_usb_status status;
	uint32_t held;

	if (qvn_transport_of(dev) == nullptr)
		return (-ENODEV);
	held = qvn_release_lock();
	status = qvn_usb_set_interface(qvn_transport_of(dev), ifnum, alternate);
	qvn_retake_lock(held);
	if (status == QVN_USB_OK)
		qvn_select_setting(dev, ifnum, alternate);
	return (qvn_errno_of_call(status));
}

int
usb_clear_halt(struct usb_device *dev, unsigned int pipe)
{
	enum qvn_usb_status status;
	uint32_t held;

	if (qvn_transport_of(dev) == nullptr)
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
	/* Completed when the transfer ends. */
	struct completion done;
	/* How the transfer ended. */
	enum qvn_usb_status status;
	/* The bytes transferred. */
	uint32_t actual;
};

/* Records how a synchronous bulk transfer ended and wakes its caller. */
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

	if (actual_length != nullptr)
		*actual_length = 0;
	if (qvn_transport_of(dev) == nullptr)
		return (-ENODEV);
	if (len < 0 || timeout < 0)
		return (-EINVAL);
	if (usb_pipetype(pipe) != PIPE_BULK) {
		printk(KERN_ERR "qvnusbdvb: only bulk endpoints are carried by usb_bulk_msg\n");
		return (-ENOSYS);
	}
	transfer = qvn_usb_transfer_create();
	if (transfer == nullptr)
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
	if (actual_length != nullptr)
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
	return (nullptr);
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
	return (nullptr);
}

/* As Linux: the interface names the setting in use, which usb_pipe_endpoint reads. */
static void
qvn_select_setting(struct usb_device *dev, uint8_t ifnum, uint8_t alternate)
{
	struct usb_interface *intf = usb_ifnum_to_if(dev, ifnum);
	struct usb_host_interface *setting = intf == nullptr ? nullptr : usb_altnum_to_altsetting(intf, alternate);

	if (setting != nullptr)
		intf->cur_altsetting = setting;
}

int
usb_endpoint_maxp(const struct usb_endpoint_descriptor *epd)
{
	return (le16_to_cpu(epd->wMaxPacketSize) & QVN_MAXP_MASK);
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
	return (nullptr);
}

int
usb_make_path(struct usb_device *dev, char *buf, size_t size)
{
	const int length = snprintf(buf, size, "usb-qvn-%d", dev->devnum);

	return (length >= 0 && (size_t)length < size ? length : -1);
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
	uint8_t descriptor[QVN_DESCRIPTOR_BYTES];
	int length;
	size_t out = 0;
	int i;

	if (buf == nullptr || size == 0 || index <= 0 || index > UINT8_MAX)
		return (-EINVAL);
	buf[0] = 0;
	length = usb_control_msg(dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_DIR_IN,
	    (USB_DT_STRING << 8) | index, QVN_LANGUAGE_EN_US, descriptor, sizeof(descriptor), QVN_STRING_TIMEOUT_MS);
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
	if (dma_addr != nullptr)
		*dma_addr = 0;
	return (kzalloc(size, mem_flags));
}

void
usb_buffer_free(struct usb_device *dev, uint32_t size, void *addr, dma_addr_t dma_addr)
{
	kfree(addr);
}
