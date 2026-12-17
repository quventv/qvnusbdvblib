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
#if !defined(__cplusplus) && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L)
#include <stdbool.h>
#endif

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
	/** DVB-T. */
	QVN_DELIVERY_DVBT,
	/** DVB-T2. */
	QVN_DELIVERY_DVBT2,
	/** DVB-C annex A, tuned with the modulation and the error correction left to the demodulator. */
	QVN_DELIVERY_DVBC,
};

/** What the demodulator receives. */
enum qvn_signal {
	/** Nothing is received. */
	QVN_SIGNAL_NONE,
	/** A carrier is seen, but the demodulator has not locked. */
	QVN_SIGNAL_CARRIER,
	/** The demodulator has locked. */
	QVN_SIGNAL_LOCKED,
};

/**
 * What a driver measures of the signal. The strength and the ratio stand only where the driver states them in decibels;
 * the quality stands only where it counts blocks.
 */
struct qvn_measures {
	/** Whether the driver states the strength in decibels. */
	bool has_strength;
	/** The strength in thousandths of a dBm. */
	int64_t strength_mdbm;
	/** Whether the driver states the carrier to noise ratio in decibels. */
	bool has_cnr;
	/** The carrier to noise ratio in thousandths of a dB. */
	int64_t cnr_mdb;
	/** Whether the driver counted blocks since the previous call, so that a quality can be told. */
	bool has_quality;
	/** The share of the blocks received since the previous call that had no error left, from 0 to 100. */
	uint8_t quality_percent;
};

/** What the frontend says of itself, before any tuning. */
struct qvn_capabilities {
	/** The lowest centre frequency in hertz; zero when the driver gives none. */
	uint32_t frequency_min_hz;
	/** The highest centre frequency in hertz; zero when the driver gives none. */
	uint32_t frequency_max_hz;
	/** The lowest symbol rate in bauds; zero when the driver gives none. */
	uint32_t symbol_rate_min;
	/** The highest symbol rate in bauds; zero when the driver gives none. */
	uint32_t symbol_rate_max;
	/** Whether the frontend selects among the pipes of a multiple-stream carrier. */
	bool multiple_stream;
	/** Whether the frontend detects the error correction itself. */
	bool fec_auto;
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
 * @param capabilities Receives what the frontend reported when the tuner was opened.
 */
void qvn_tuner_capabilities(const struct qvn_tuner *tuner, struct qvn_capabilities *capabilities);

/**
 * @param tuner The tuner.
 * @param delivery A delivery system.
 * @return Whether the frontend lists the system among those it receives.
 */
bool qvn_tuner_receives(const struct qvn_tuner *tuner, enum qvn_delivery delivery);

/**
 * Tunes a terrestrial carrier and passes the whole multiplex to qvn_tuner_read.
 *
 * @param tuner The tuner.
 * @param delivery QVN_DELIVERY_DVBT or QVN_DELIVERY_DVBT2.
 * @param frequency_hz The centre frequency.
 * @param bandwidth_hz The channel bandwidth.
 * @param plp The physical layer pipe of a DVB-T2 multiplex, or NULL to leave the choice to the demodulator.
 * @return Whether the request was accepted; reception is reported by qvn_tuner_signal.
 */
enum qvn_dvb_result qvn_tuner_tune_terrestrial(struct qvn_tuner *tuner, enum qvn_delivery delivery, uint32_t frequency_hz,
    uint32_t bandwidth_hz, const uint8_t *plp);

/**
 * Tunes a cable carrier and passes the whole multiplex to qvn_tuner_read.
 *
 * @param tuner The tuner.
 * @param frequency_hz The centre frequency.
 * @param symbol_rate The symbol rate in bauds.
 * @return Whether the request was accepted; reception is reported by qvn_tuner_signal.
 */
enum qvn_dvb_result qvn_tuner_tune_cable(struct qvn_tuner *tuner, uint32_t frequency_hz, uint32_t symbol_rate);

/**
 * @param tuner The tuner.
 * @param signal Receives what is received, when the result is QVN_DVB_OK.
 * @return Whether the demodulator answered.
 */
enum qvn_dvb_result qvn_tuner_signal(struct qvn_tuner *tuner, enum qvn_signal *signal);

/**
 * @param tuner The tuner.
 * @param measures Receives the strength in thousandths of a dBm, the carrier to noise ratio in thousandths of a dB and
 *        the quality, each flagged where the driver states it. The quality counts the blocks since the previous call on
 *        this tuner, so the first call after a tuning has none.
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
 * @param overflowed Set to whether the driver dropped data because it was read too slowly.
 * @return Whether the read succeeded.
 */
enum qvn_dvb_result qvn_tuner_read(struct qvn_tuner *tuner, uint8_t *data, size_t capacity, size_t *length,
    bool *overflowed);

/** Stops the stream; the tuner stays open. */
void qvn_tuner_stop(struct qvn_tuner *tuner);

#ifdef __cplusplus
}
#endif

#endif
