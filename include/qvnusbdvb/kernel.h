/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * The C boundary of the hosted Linux drivers. Nothing here exposes a kernel type, so C++ can include it.
 */

#ifndef QVNUSBDVB_KERNEL_H
#define QVNUSBDVB_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the shim's threads and runs the init function of every linked module.
 * A second call does nothing.
 *
 * @param firmware_directory The folder the user named for firmware files, or NULL when none was named.
 */
void qvn_kernel_start(const char *firmware_directory);

/**
 * Names the hosted USB driver whose device table lists an identifier.
 *
 * @param vendor The USB vendor identifier.
 * @param product The USB product identifier.
 * @return The driver name, or NULL when no registered driver claims the device.
 */
const char *qvn_usb_driver_for(uint16_t vendor, uint16_t product);

/** A USB device a hosted driver lists in its table. */
struct qvn_supported_device {
	/** The USB vendor identifier. */
	uint16_t vendor;
	/** The USB product identifier. */
	uint16_t product;
	/** The name of the driver that lists it; valid for the life of the program. */
	const char *driver;
};

/**
 * Reads the device tables of the hosted drivers, one entry at a time. An identifier two drivers list comes once for each.
 *
 * @param index The position, from zero, in the order of the drivers and of their tables.
 * @param device Receives the entry, when the result is non-zero.
 * @return Non-zero when there is an entry at the position; zero past the last one.
 */
int qvn_usb_supported(size_t index, struct qvn_supported_device *device);

/**
 * Takes one message of a hosted driver. The host implements it; drivers call it from any thread.
 *
 * @param line The message, opening with "ERR:", "WARN:", "INFO:", "NOTICE:" or "DBG:" when the driver said so.
 */
void qvn_kernel_message(const char *line);

#ifdef __cplusplus
}
#endif

#endif
