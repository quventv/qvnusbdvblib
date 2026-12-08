/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * The demodulator and tuner of the WinTV-soloHD, attached for the tests: on a scripted I2C bus, or on an
 * adapter of the kernel side.
 */

#ifndef QVN_TESTS_SOLOHD_CHIPS_H
#define QVN_TESTS_SOLOHD_CHIPS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** An I2C bus supplied by the caller. */
struct qvn_i2c_bus {
	/**
	 * Carries out one message.
	 *
	 * @param context The context of the bus.
	 * @param address The 7-bit address.
	 * @param read Non-zero to fill data from the device, zero to send data to it.
	 * @param data The bytes of the message.
	 * @param length The number of bytes.
	 * @return 0, or a negative errno value when the message is not acknowledged.
	 */
	int (*transfer)(void *context, uint16_t address, int read, uint8_t *data, uint16_t length);

	/** Passed back to transfer. */
	void *context;
};

/** How far attaching the chips of the WinTV-soloHD got. */
enum qvn_attach {
	/** The bus could not be registered. */
	QVN_ATTACH_NO_BUS,
	/** si2168 refused the demodulator. */
	QVN_ATTACH_NO_DEMODULATOR,
	/** si2168 attached and si2157 refused the tuner. */
	QVN_ATTACH_NO_TUNER,
	/** Both drivers attached. */
	QVN_ATTACH_COMPLETE,
};

/**
 * Runs the probe functions of si2168 and si2157 as em28xx-dvb.c does for this board, then releases both.
 * qvn_kernel_start must have run.
 *
 * @param bus The bus the demodulator sits on; the tuner is reached through the demodulator.
 * @return How far the attachment got.
 */
enum qvn_attach qvn_attach_solohd_chips(const struct qvn_i2c_bus *bus);

struct dvb_frontend;
struct i2c_adapter;
struct i2c_client;

/** The attached chips. */
struct qvn_solohd_chips {
	/** The frontend si2168 filled, or NULL. */
	struct dvb_frontend *frontend;
	/** The demodulator, or NULL. */
	struct i2c_client *demodulator;
	/** The tuner, or NULL. */
	struct i2c_client *tuner;
};

/**
 * Probes both chips as em28xx-dvb.c does for this board. Kernel side only.
 *
 * @param adapter The bus the demodulator sits on; the tuner is reached through the demodulator.
 * @param chips Receives what attached.
 * @return How far the attachment got.
 */
enum qvn_attach qvn_solohd_attach(struct i2c_adapter *adapter, struct qvn_solohd_chips *chips);

/**
 * Releases what qvn_solohd_attach attached. Kernel side only.
 *
 * @param chips The chips; empty afterwards.
 */
void qvn_solohd_release(struct qvn_solohd_chips *chips);

#ifdef __cplusplus
}
#endif

#endif
