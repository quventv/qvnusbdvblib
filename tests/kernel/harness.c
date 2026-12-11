/* SPDX-License-Identifier: GPL-2.0-only */
/* Sets the fields of struct em28xx that its register, I2C and streaming functions read. */

#include <media/dvb_frontend.h>

#include "em28xx.h"
#include "harness.h"
#include "solohd_chips.h"
#include "usb_core.h"

#define QVN_STREAM_ENDPOINT 0x84
#define QVN_ISOC_PACKET_SIZE 940

struct qvn_harness {
	struct em28xx dev;
	struct qvn_usb_node *node;
	struct qvn_stream_counts counts;
};

struct qvn_harness *
qvn_harness_open(struct qvn_usb_transport *transport, int bulk)
{
	struct qvn_harness *harness = kzalloc(sizeof(*harness), GFP_KERNEL);
	struct em28xx *dev;

	if (harness == NULL)
		return (NULL);
	dev = &harness->dev;
	{
		const struct qvn_usb_description description = {
			.speed = QVN_USB_SPEED_HIGH,
			.alternate_count = 1,
		};

		harness->node = qvn_usb_node_create(transport, &description);
	}
	if (harness->node == NULL) {
		kfree(harness);
		return (NULL);
	}
	dev->intf = qvn_usb_node_interface(harness->node, 0);
	dev->chip_id = CHIP_ID_EM28178;
	dev->ts = PRIMARY_TS;
	dev->mode = EM28XX_DIGITAL_MODE;
	dev->dvb_ep_bulk = QVN_STREAM_ENDPOINT;
	dev->dvb_ep_isoc = QVN_STREAM_ENDPOINT;
	dev->dvb_max_pkt_size_isoc = QVN_ISOC_PACKET_SIZE;
	dev->dvb_xfer_bulk = bulk != 0;
	dev->def_i2c_bus = 1;
	dev->i2c_speed = EM28XX_I2C_FREQ_400_KHZ;
	dev->em28xx_write_regs = em28xx_write_regs;
	dev->em28xx_read_reg = em28xx_read_reg;
	dev->em28xx_read_reg_req_len = em28xx_read_reg_req_len;
	dev->em28xx_write_regs_req = em28xx_write_regs_req;
	dev->em28xx_read_reg_req = em28xx_read_reg_req;
	mutex_init(&dev->ctrl_urb_lock);
	spin_lock_init(&dev->slock);
	rt_mutex_init(&dev->i2c_bus_lock);
	return (harness);
}

void
qvn_harness_close(struct qvn_harness *harness)
{
	if (harness == NULL)
		return;
	qvn_usb_node_destroy(harness->node);
	kfree(harness);
}

int
qvn_harness_read_register(struct qvn_harness *harness, uint16_t reg)
{
	return (em28xx_read_reg(&harness->dev, reg));
}

int
qvn_harness_write_register(struct qvn_harness *harness, uint16_t reg, uint8_t value)
{
	return (em28xx_write_reg(&harness->dev, reg, value));
}

int
qvn_harness_bulk_read(struct qvn_harness *harness, uint8_t endpoint, uint8_t *data, int length, int timeout_ms,
    int *actual_length)
{
	struct usb_device *udev = interface_to_usbdev(harness->dev.intf);

	return (usb_bulk_msg(udev, usb_rcvbulkpipe(udev, endpoint & 0x0F), data, length, actual_length, timeout_ms));
}

int
qvn_harness_string(struct qvn_harness *harness, int index, char *buffer, size_t size)
{
	return (usb_string(interface_to_usbdev(harness->dev.intf), index, buffer, size));
}

int
qvn_harness_control_read(struct qvn_harness *harness, uint8_t request, uint16_t index, uint8_t *data,
    uint16_t length, uint32_t timeout_ms)
{
	struct usb_device *udev = interface_to_usbdev(harness->dev.intf);

	return (usb_control_msg(udev, usb_rcvctrlpipe(udev, 0), request,
	    USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE, 0, index, data, length, timeout_ms));
}

int
qvn_harness_control_read_locked(struct qvn_harness *harness, uint8_t *data, uint16_t length)
{
	unsigned long outer;
	unsigned long inner;
	int result;

	spin_lock_irqsave(&harness->dev.slock, outer);
	spin_lock_irqsave(&harness->dev.slock, inner);
	result = qvn_harness_control_read(harness, 0, 0, data, length, 1000);
	spin_unlock_irqrestore(&harness->dev.slock, inner);
	spin_unlock_irqrestore(&harness->dev.slock, outer);
	return (result);
}

static void
qvn_harness_control_done(struct urb *urb)
{
	complete(urb->context);
}

int
qvn_harness_control_urb(struct qvn_harness *harness, uint16_t reg, uint8_t *data, uint16_t length, uint32_t *actual)
{
	return (qvn_harness_control_urb_claiming(harness, reg, data, length, length, actual));
}

int
qvn_harness_control_urb_claiming(struct qvn_harness *harness, uint16_t reg, uint8_t *data, uint16_t length,
    uint16_t claimed, uint32_t *actual)
{
	struct usb_device *udev = interface_to_usbdev(harness->dev.intf);
	uint8_t setup[8] = {
		USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE, 0, 0, 0, reg & 0xFF, reg >> 8, claimed & 0xFF, claimed >> 8,
	};
	struct completion done;
	struct urb *urb = usb_alloc_urb(0, GFP_KERNEL);
	int status;

	if (urb == NULL)
		return (-ENOMEM);
	init_completion(&done);
	usb_fill_control_urb(urb, udev, usb_rcvctrlpipe(udev, 0), setup, data, length, qvn_harness_control_done, &done);
	status = usb_submit_urb(urb, GFP_KERNEL);
	if (status == 0) {
		wait_for_completion(&done);
		status = urb->status;
		*actual = urb->actual_length;
	}
	usb_free_urb(urb);
	return (status);
}

int
qvn_harness_interrupt_interval(struct qvn_harness *harness, int interval)
{
	struct urb *urb = usb_alloc_urb(0, GFP_KERNEL);
	uint8_t data[1];
	int result;

	if (urb == NULL)
		return (-ENOMEM);
	usb_fill_int_urb(urb, interface_to_usbdev(harness->dev.intf), usb_rcvintpipe(interface_to_usbdev(harness->dev.intf), 1),
	    data, sizeof(data), qvn_harness_control_done, NULL, interval);
	result = urb->interval;
	usb_free_urb(urb);
	return (result);
}

/* What em28xx_irq_callback hands every completed URB to, under dev->slock. */
static int
qvn_harness_copy(struct em28xx *dev, struct urb *urb)
{
	struct qvn_harness *harness = container_of(dev, struct qvn_harness, dev);
	struct qvn_stream_counts *counts = &harness->counts;
	const uint8_t *data = urb->transfer_buffer;
	int i;

	counts->completions++;
	if (urb->status != 0) {
		counts->errors++;
		counts->last_error = urb->status;
		return (0);
	}
	if (urb->number_of_packets == 0) {
		counts->bytes += urb->actual_length;
		if (urb->actual_length != 0 && data[0] != 0x47)
			counts->misaligned++;
		return (0);
	}
	for (i = 0; i < urb->number_of_packets; i++) {
		counts->bytes += urb->iso_frame_desc[i].actual_length;
		if (urb->iso_frame_desc[i].actual_length != 0 && data[urb->iso_frame_desc[i].offset] != 0x47)
			counts->misaligned++;
	}
	return (0);
}

int
qvn_harness_start_stream(struct qvn_harness *harness)
{
	struct em28xx *dev = &harness->dev;
	const int bulk = dev->dvb_xfer_bulk;
	const int packet_size = bulk ? 512 : QVN_ISOC_PACKET_SIZE;
	const int packets = bulk ? EM28XX_DVB_BULK_PACKET_MULTIPLIER : EM28XX_DVB_NUM_ISOC_PACKETS;
	int error = em28xx_alloc_urbs(dev, EM28XX_DIGITAL_MODE, bulk, EM28XX_DVB_NUM_BUFS, packet_size, packets);

	if (error != 0)
		return (error);
	return (em28xx_init_usb_xfer(dev, EM28XX_DIGITAL_MODE, bulk, EM28XX_DVB_NUM_BUFS, packet_size, packets,
	    qvn_harness_copy));
}

void
qvn_harness_stop_stream(struct qvn_harness *harness)
{
	em28xx_uninit_usb_xfer(&harness->dev, EM28XX_DIGITAL_MODE);
}

void
qvn_harness_stream_counts(struct qvn_harness *harness, struct qvn_stream_counts *counts)
{
	unsigned long flags;

	spin_lock_irqsave(&harness->dev.slock, flags);
	*counts = harness->counts;
	spin_unlock_irqrestore(&harness->dev.slock, flags);
}

int
qvn_harness_clear_stream_halt(struct qvn_harness *harness)
{
	struct usb_device *udev = interface_to_usbdev(harness->dev.intf);

	return (usb_clear_halt(udev, usb_rcvbulkpipe(udev, QVN_STREAM_ENDPOINT)));
}

enum qvn_attach
qvn_harness_attach_chips(struct qvn_harness *harness, int *init_result)
{
	struct em28xx *dev = &harness->dev;
	struct qvn_solohd_chips chips;
	enum qvn_attach reached;

	if (em28xx_i2c_register(dev, 1, EM28XX_I2C_ALGO_EM28XX) != 0)
		return (QVN_ATTACH_NO_BUS);
	reached = qvn_solohd_attach(&dev->i2c_adap[1], &chips);
	if (chips.demodulator != NULL)
		*init_result = chips.frontend->ops.init(chips.frontend);
	qvn_solohd_release(&chips);
	em28xx_i2c_unregister(dev, 1);
	return (reached);
}

/* webcamd defines EREMOTEIO as EIO, so a driver's EREMOTEIO is reported as EIO. */
const char *
qvn_harness_errno(int error)
{
	switch (error < 0 ? -error : error) {
	case 0:
		return ("0");
	case EIO:
		return ("EIO");
	case ENOENT:
		return ("ENOENT");
	case EINVAL:
		return ("EINVAL");
	case ENODEV:
		return ("ENODEV");
	case EPIPE:
		return ("EPIPE");
	case ETIMEDOUT:
		return ("ETIMEDOUT");
	case ESHUTDOWN:
		return ("ESHUTDOWN");
	case ECONNRESET:
		return ("ECONNRESET");
	case EBADR:
		return ("EBADR");
	default:
		return ("?");
	}
}
