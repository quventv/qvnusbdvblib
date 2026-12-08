/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Attaches the demodulator and the tuner of the WinTV-soloHD.
 * The addresses and the two configurations are those of em28178_dvb_init_pctv_292e in em28xx-dvb.c,
 * which is static and needs a bound em28xx device.
 */

#include <media/dvb_frontend.h>
#include <media/dvbdev.h>

#include "si2157.h"
#include "si2168.h"
#include "solohd_chips.h"

/* Hands each message of a transfer to the caller's bus and stops at the first refusal. */
static int
qvn_i2c_transfer(struct i2c_adapter *adapter, struct i2c_msg *messages, int count)
{
	const struct qvn_i2c_bus *bus = adapter->algo_data;
	int i;

	for (i = 0; i < count; i++) {
		int error = bus->transfer(bus->context, messages[i].addr, (messages[i].flags & I2C_M_RD) != 0,
		    (uint8_t *)messages[i].buf, messages[i].len);

		if (error < 0)
			return (error);
	}
	return (count);
}

/* The caller's bus carries plain I2C messages only. */
static u32
qvn_i2c_functionality(struct i2c_adapter *adapter)
{
	return (I2C_FUNC_I2C);
}

static const struct i2c_algorithm qvn_i2c_algorithm = {
	.master_xfer = qvn_i2c_transfer,
	.functionality = qvn_i2c_functionality,
};

enum qvn_attach
qvn_solohd_attach(struct i2c_adapter *adapter, struct qvn_solohd_chips *chips)
{
	struct i2c_adapter *behind_demodulator = NULL;
	struct si2168_config si2168_config = {};
	struct si2157_config si2157_config = {};

	memset(chips, 0, sizeof(*chips));
	si2168_config.i2c_adapter = &behind_demodulator;
	si2168_config.fe = &chips->frontend;
	si2168_config.ts_mode = SI2168_TS_PARALLEL;
	si2168_config.spectral_inversion = true;
	chips->demodulator = dvb_module_probe("si2168", NULL, adapter, 0x64, &si2168_config);
	if (chips->demodulator == NULL)
		return (QVN_ATTACH_NO_DEMODULATOR);
	si2157_config.fe = chips->frontend;
	si2157_config.if_port = 1;
	chips->tuner = dvb_module_probe("si2157", NULL, behind_demodulator, 0x60, &si2157_config);
	return (chips->tuner == NULL ? QVN_ATTACH_NO_TUNER : QVN_ATTACH_COMPLETE);
}

void
qvn_solohd_release(struct qvn_solohd_chips *chips)
{
	dvb_module_release(chips->tuner);
	dvb_module_release(chips->demodulator);
	memset(chips, 0, sizeof(*chips));
}

enum qvn_attach
qvn_attach_solohd_chips(const struct qvn_i2c_bus *bus)
{
	struct i2c_adapter adapter = {
		.algo = &qvn_i2c_algorithm,
		.algo_data = (void *)bus,
		.name = "qvnusbdvb",
	};
	struct qvn_solohd_chips chips;
	enum qvn_attach reached;

	if (i2c_add_adapter(&adapter) != 0)
		return (QVN_ATTACH_NO_BUS);
	reached = qvn_solohd_attach(&adapter, &chips);
	qvn_solohd_release(&chips);
	i2c_del_adapter(&adapter);
	return (reached);
}
