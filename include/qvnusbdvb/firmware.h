/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * Firmware files, read from a folder the user names. Nothing is downloaded and nothing is embedded.
 */

#ifndef QVNUSBDVB_FIRMWARE_H
#define QVNUSBDVB_FIRMWARE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Whether a firmware file could be read. */
enum qvn_firmware_result {
	/** The file was read. */
	QVN_FIRMWARE_OK,
	/** There is no such file, or no folder was named. A driver may try another name. */
	QVN_FIRMWARE_ABSENT,
	/** The file is there and cannot be used. */
	QVN_FIRMWARE_UNUSABLE,
};

/**
 * Names the folder firmware files are read from.
 *
 * @param directory The folder, or NULL when the user named none.
 */
void qvn_firmware_configure(const char *directory);

/**
 * Reads a whole firmware file.
 *
 * @param name The name a driver asks for: a file, or one folder and a file in it.
 * @param data Receives the content, released with free(). Untouched unless the result is QVN_FIRMWARE_OK.
 * @param size Receives the number of bytes.
 * @return Whether the file was read.
 */
enum qvn_firmware_result qvn_firmware_read(const char *name, uint8_t **data, size_t *size);

#ifdef __cplusplus
}
#endif

#endif
