/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * One tuning session on the first DVB adapter, through the device files dvb-core registers: what a Linux
 * program does with /dev/dvb/adapter0.
 */

#ifndef QVNUSBDVB_DVB_H
#define QVNUSBDVB_DVB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** How a call on the tuner ended. */
enum qvn_dvb_result {
	/** The call succeeded. */
	QVN_DVB_OK,
	/** The demodulator has not started, so there is nothing to report yet. */
	QVN_DVB_NOT_READY,
	/** The device is gone. */
	QVN_DVB_REMOVED,
	/** The driver refused or failed. */
	QVN_DVB_FAILED,
};

/** The delivery systems the hosted demodulator is driven in. */
enum qvn_delivery {
	QVN_DELIVERY_DVBT,
	QVN_DELIVERY_DVBT2,
};

/** What the demodulator receives. */
enum qvn_signal {
	QVN_SIGNAL_NONE,
	QVN_SIGNAL_CARRIER,
	QVN_SIGNAL_LOCKED,
};

/** What a driver measures of the signal; each value stands only where the driver states it in decibels. */
struct qvn_measures {
	int has_strength;
	int64_t strength_mdbm;
	int has_cnr;
	int64_t cnr_mdb;
};

/** An open tuner. */
struct qvn_tuner;

/** @return The tuner of the bound device, or NULL when there is none or it is in use. */
struct qvn_tuner *qvn_tuner_open(void);

/** @param tuner The tuner, or NULL. */
void qvn_tuner_close(struct qvn_tuner *tuner);

/** @return The name the demodulator driver gives its frontend. */
const char *qvn_tuner_name(const struct qvn_tuner *tuner);

/**
 * @param tuner The tuner.
 * @param delivery A delivery system.
 * @return Non-zero when the frontend lists the system among those it receives.
 */
int qvn_tuner_receives(const struct qvn_tuner *tuner, enum qvn_delivery delivery);

/**
 * Tunes and passes the whole multiplex to qvn_tuner_read.
 *
 * @param tuner The tuner.
 * @param delivery The delivery system.
 * @param frequency_hz The centre frequency.
 * @param bandwidth_hz The channel bandwidth.
 * @param plp The physical layer pipe of a DVB-T2 multiplex, or NULL to leave the choice to the demodulator.
 * @return Whether the request was accepted; reception is reported by qvn_tuner_signal.
 */
enum qvn_dvb_result qvn_tuner_tune(struct qvn_tuner *tuner, enum qvn_delivery delivery, uint32_t frequency_hz,
    uint32_t bandwidth_hz, const uint8_t *plp);

/**
 * @param tuner The tuner.
 * @param signal Receives what is received, when the result is QVN_DVB_OK.
 * @return Whether the demodulator answered.
 */
enum qvn_dvb_result qvn_tuner_signal(struct qvn_tuner *tuner, enum qvn_signal *signal);

/**
 * @param tuner The tuner.
 * @param measures Receives the strength in thousandths of a dBm and the carrier to noise ratio in thousandths of a
 *        dB, each flagged where the driver states it.
 * @return Whether the frontend answered.
 */
enum qvn_dvb_result qvn_tuner_measures(struct qvn_tuner *tuner, struct qvn_measures *measures);

/**
 * Reads transport packets without waiting.
 *
 * @param tuner The tuner.
 * @param data Receives the bytes.
 * @param capacity The size of data.
 * @param length Receives the bytes read, possibly zero.
 * @param overflowed Set to non-zero when the driver dropped data because it was read too slowly.
 * @return Whether the read succeeded.
 */
enum qvn_dvb_result qvn_tuner_read(struct qvn_tuner *tuner, uint8_t *data, size_t capacity, size_t *length,
    int *overflowed);

/** Stops the stream; the tuner stays open. */
void qvn_tuner_stop(struct qvn_tuner *tuner);

#ifdef __cplusplus
}
#endif

#endif
