/* SPDX-License-Identifier: GPL-2.0-only */
/* The bus speeds of FreeBSD's libusb20, which webcamd's headers use as the Linux USB_SPEED_ values. */

#ifndef QVN_DARWIN_LIBUSB20_H
#define QVN_DARWIN_LIBUSB20_H

enum {
	LIBUSB20_SPEED_UNKNOWN,
	LIBUSB20_SPEED_LOW,
	LIBUSB20_SPEED_FULL,
	LIBUSB20_SPEED_HIGH,
	LIBUSB20_SPEED_VARIABLE,
	LIBUSB20_SPEED_SUPER,
};

struct libusb20_device;
struct libusb20_backend;
struct libusb20_transfer;

#endif
