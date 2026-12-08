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
