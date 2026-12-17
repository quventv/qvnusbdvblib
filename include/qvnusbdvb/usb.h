/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * The C boundary between the kernel side and a USB transport. Statuses are named rather than numbered,
 * because the errno values of the hosted drivers are not those of the host.
 */

#ifndef QVNUSBDVB_USB_H
#define QVNUSBDVB_USB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** How a transfer, or a request to make one, ended. */
enum qvn_usb_status {
	/** The transfer completed, possibly with fewer bytes than asked. */
	QVN_USB_OK,
	/** The device did not answer in time. */
	QVN_USB_TIMED_OUT,
	/** The endpoint is halted. */
	QVN_USB_STALLED,
	/** The device is gone. */
	QVN_USB_DISCONNECTED,
	/** The transfer was cancelled. */
	QVN_USB_CANCELLED,
	/** The device sent more than the buffer holds. */
	QVN_USB_OVERFLOW,
	/** Any other failure of the bus. */
	QVN_USB_FAILED,
	/** The transfer is already under way. */
	QVN_USB_BUSY,
	/** The call is not allowed now: a kill is waiting, or it would block the completion thread. */
	QVN_USB_REFUSED,
};

/** The transfer types the transport carries. */
enum qvn_usb_type {
	/** A control transfer on endpoint zero. */
	QVN_USB_CONTROL,
	/** A bulk transfer. */
	QVN_USB_BULK,
	/** An isochronous transfer. */
	QVN_USB_ISOCHRONOUS,
};

/** One packet of an isochronous transfer. */
struct qvn_usb_iso_packet {
	/** Where the packet starts in the buffer; packets are contiguous. */
	uint32_t offset;
	/** The room for the packet. */
	uint32_t length;
	/** The bytes transferred. */
	uint32_t actual_length;
	/** How this packet ended. */
	enum qvn_usb_status status;
};

/** What to transfer. Everything it points to stays valid until the completion has been delivered. */
struct qvn_usb_request {
	/** The transfer type. */
	enum qvn_usb_type type;
	/** The endpoint address, bit 7 set for device to host. Zero for control. */
	uint8_t endpoint;
	/** The eight bytes of the setup stage of a control transfer. */
	uint8_t setup[8];
	/** The data. */
	uint8_t *buffer;
	/** The size of the buffer. */
	uint32_t length;
	/** The packets of an isochronous transfer. */
	struct qvn_usb_iso_packet *packets;
	/** The number of packets. */
	uint32_t packet_count;
};

/**
 * Called once for each accepted submission, on the completion thread of the transport.
 *
 * @param context The context given to the submission.
 * @param status How the transfer ended.
 * @param actual_length The bytes transferred.
 */
typedef void (*qvn_usb_done)(void *context, enum qvn_usb_status status, uint32_t actual_length);

/** The most interfaces, alternate settings in all and endpoints of one setting a description holds. */
#define QVN_USB_MAX_INTERFACES 8
#define QVN_USB_MAX_ALTERNATES 32
#define QVN_USB_MAX_ENDPOINTS 16

/** The speed a device runs at. */
enum qvn_usb_speed {
	/** The speed is not known. */
	QVN_USB_SPEED_UNKNOWN,
	/** 1.5 Mbit/s. */
	QVN_USB_SPEED_LOW,
	/** 12 Mbit/s. */
	QVN_USB_SPEED_FULL,
	/** 480 Mbit/s. */
	QVN_USB_SPEED_HIGH,
	/** 5 Gbit/s and above. */
	QVN_USB_SPEED_SUPER,
};

/** An endpoint descriptor. */
struct qvn_usb_endpoint {
	/** The endpoint address, bit 7 set for device to host. */
	uint8_t address;
	/** The transfer type and its options, as the descriptor carries them. */
	uint8_t attributes;
	/** The largest packet the endpoint takes. */
	uint16_t max_packet_size;
	/** The polling interval of the endpoint. */
	uint8_t interval;
};

/** One alternate setting of an interface. */
struct qvn_usb_alternate {
	/** The interface the setting belongs to. */
	uint8_t interface_number;
	/** The number of the setting. */
	uint8_t alternate;
	/** The class of the interface. */
	uint8_t interface_class;
	/** The subclass of the interface. */
	uint8_t interface_subclass;
	/** The protocol of the interface. */
	uint8_t interface_protocol;
	/** The number of endpoints below. */
	uint8_t endpoint_count;
	/** The endpoints of the setting. */
	struct qvn_usb_endpoint endpoints[QVN_USB_MAX_ENDPOINTS];
};

/** What a driver reads of a device before it talks to it. */
struct qvn_usb_description {
	/** The vendor identifier. */
	uint16_t vendor;
	/** The product identifier. */
	uint16_t product;
	/** The release number of the device. */
	uint16_t release;
	/** The class of the device. */
	uint8_t device_class;
	/** The speed the device runs at. */
	enum qvn_usb_speed speed;
	/** The manufacturer string, empty when the device has none. */
	char manufacturer[64];
	/** The product string, empty when the device has none. */
	char product_name[64];
	/** The number of settings below. */
	uint8_t alternate_count;
	/** The settings of all interfaces, those of one interface together and in order. */
	struct qvn_usb_alternate alternates[QVN_USB_MAX_ALTERNATES];
};

/** An open device. */
struct qvn_usb_transport;
/** A transfer that can be submitted again once completed. */
struct qvn_usb_transfer;

/** @return A new idle transfer, or NULL when memory runs out. */
struct qvn_usb_transfer *qvn_usb_transfer_create(void);

/**
 * Releases a transfer that is idle or inside its own completion.
 *
 * @param transfer The transfer, or NULL.
 */
void qvn_usb_transfer_destroy(struct qvn_usb_transfer *transfer);

/**
 * Starts a transfer.
 *
 * @param transport The device.
 * @param transfer An idle transfer, or one inside its own completion.
 * @param request What to transfer.
 * @param timeout_ms The time the device has, zero for no limit.
 * @param done Called when the transfer ends; not called when the submission is not accepted.
 * @param context Passed to done.
 * @return QVN_USB_OK when accepted.
 */
enum qvn_usb_status qvn_usb_submit(struct qvn_usb_transport *transport, struct qvn_usb_transfer *transfer,
    const struct qvn_usb_request *request, uint32_t timeout_ms, qvn_usb_done done, void *context);

/**
 * Cancels a transfer and returns once its completion has run. Called from the completion thread it
 * only asks for the cancellation, because waiting there would never end.
 *
 * @param transport The device.
 * @param transfer The transfer.
 */
void qvn_usb_kill(struct qvn_usb_transport *transport, struct qvn_usb_transfer *transfer);

/**
 * Makes a control transfer and waits for it. Refused on the completion thread.
 *
 * @param transport The device.
 * @param setup The eight bytes of the setup stage.
 * @param data The data stage, of the length the setup names.
 * @param length The size of data.
 * @param timeout_ms The time the device has, zero for no limit.
 * @param actual_length Receives the bytes transferred.
 * @return How the transfer ended.
 */
enum qvn_usb_status qvn_usb_control(struct qvn_usb_transport *transport, const uint8_t setup[8], uint8_t *data,
    uint16_t length, uint32_t timeout_ms, uint32_t *actual_length);

/**
 * Selects an alternate setting. Refused on the completion thread.
 *
 * @param transport The device.
 * @param interface_number The interface.
 * @param alternate The alternate setting.
 * @return How the request ended.
 */
enum qvn_usb_status qvn_usb_set_interface(struct qvn_usb_transport *transport, uint8_t interface_number, uint8_t alternate);

/**
 * Clears the halt of an endpoint. Refused on the completion thread.
 *
 * @param transport The device.
 * @param endpoint The endpoint address.
 * @return How the request ended.
 */
enum qvn_usb_status qvn_usb_clear_halt(struct qvn_usb_transport *transport, uint8_t endpoint);

#ifdef __cplusplus
}
#endif

#endif
