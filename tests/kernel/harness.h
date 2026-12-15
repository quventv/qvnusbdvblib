/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * @file
 * The register, I2C and streaming code of em28xx, run over a transport without its probe function.
 * Results are the errno values of the hosted drivers; qvn_harness_errno names them.
 */

#ifndef QVN_TESTS_HARNESS_H
#define QVN_TESTS_HARNESS_H

#include <qvnusbdvb/kernel.h>
#include <qvnusbdvb/usb.h>

#include "solohd_chips.h"

#ifdef __cplusplus
extern "C" {
#endif

/** An em28xx device over a transport. */
struct qvn_harness;

/** What the streaming URBs delivered. */
struct qvn_stream_counts {
	/** Completions seen. */
	uint64_t completions;
	/** Bytes received. */
	uint64_t bytes;
	/** Completions with a status other than zero. */
	uint64_t errors;
	/** Transfers whose data does not start with a sync byte. */
	uint64_t misaligned;
	/** Whole transport packets seen. */
	uint64_t packets;
	/** Packets whose running number does not follow the one before, that is, packets the stream lost or reordered. */
	uint64_t gaps;
	/** The status of the last failed completion. */
	int last_error;
};

/**
 * @param transport The device, which must outlive the harness.
 * @param bulk Non-zero to stream with bulk URBs, zero for isochronous ones.
 * @return The harness, or NULL when memory runs out.
 */
struct qvn_harness *qvn_harness_open(struct qvn_usb_transport *transport, int bulk);

/** @param harness The harness, with streaming stopped. */
void qvn_harness_close(struct qvn_harness *harness);

/** @return The value of a bridge register through em28xx_read_reg, or a negative errno. */
int qvn_harness_read_register(struct qvn_harness *harness, uint16_t reg);

/** @return What em28xx_write_reg answers: the bytes written, or a negative errno. */
int qvn_harness_write_register(struct qvn_harness *harness, uint16_t reg, uint8_t value);

/** @return What usb_bulk_msg answers on an endpoint, with the bytes it reports in actual_length. */
int qvn_harness_bulk_read(struct qvn_harness *harness, uint8_t endpoint, uint8_t *data, int length, int timeout_ms,
    int *actual_length);

/** @return What usb_string answers for a string descriptor. */
int qvn_harness_string(struct qvn_harness *harness, int index, char *buffer, size_t size);

/** @return What usb_control_msg answers to a vendor read. */
int qvn_harness_control_read(struct qvn_harness *harness, uint8_t request, uint16_t index, uint8_t *data,
    uint16_t length, uint32_t timeout_ms);

/**
 * Makes a vendor read while holding the lock spin_lock maps to, twice nested, as a driver does when it
 * reads a register under its own lock. The completions of a running stream need that lock too.
 *
 * @return What usb_control_msg answers.
 */
int qvn_harness_control_read_locked(struct qvn_harness *harness, uint8_t *data, uint16_t length);

/** Reads with a control URB and waits for its completion. @return The URB status. */
int qvn_harness_control_urb(struct qvn_harness *harness, uint16_t reg, uint8_t *data, uint16_t length, uint32_t *actual);

/** Submits a control URB whose setup states another length than its buffer. @return What usb_submit_urb answers, or the URB status. */
int qvn_harness_control_urb_claiming(struct qvn_harness *harness, uint16_t reg, uint8_t *data, uint16_t length,
    uint16_t claimed, uint32_t *actual);

/** Fills an interrupt URB of the high-speed device with an interval. @return The interval the URB was given. */
int qvn_harness_interrupt_interval(struct qvn_harness *harness, int interval);

/** Starts streaming with em28xx_alloc_urbs and em28xx_init_usb_xfer. @return Zero or a negative errno. */
int qvn_harness_start_stream(struct qvn_harness *harness);

/** Stops streaming with em28xx_uninit_usb_xfer. */
void qvn_harness_stop_stream(struct qvn_harness *harness);

/** @param counts Receives what the stream delivered so far. */
void qvn_harness_stream_counts(struct qvn_harness *harness, struct qvn_stream_counts *counts);

/** @return Zero or a negative errno from usb_clear_halt on the stream endpoint. */
int qvn_harness_clear_stream_halt(struct qvn_harness *harness);

/**
 * Registers the bridge's I2C bus, probes the demodulator and tuner through it and initialises the
 * demodulator, which downloads its firmware.
 *
 * @param harness The harness.
 * @param init_result Receives what the initialisation answered, when the demodulator attached.
 * @return How far the attachment got.
 */
enum qvn_attach qvn_harness_attach_chips(struct qvn_harness *harness, int *init_result);

/** @return How many of two negative interface indices, one of them the lowest an int holds, name an interface. */
int qvn_harness_interfaces_below_zero(struct qvn_harness *harness);

/**
 * Submits an isochronous URB, cancels it and submits it again naming another count of packets.
 *
 * @param harness The harness, of the isochronous kind.
 * @param allocated The packets the URB is made for.
 * @param again The packets the second submission names.
 * @param first Receives what the first submission answered.
 * @return What the second submission answered.
 */
int qvn_harness_resubmit_packets(struct qvn_harness *harness, int allocated, int again, int *first);

/** @return What usb_submit_urb answers to a control URB that names a negative count of packets. */
int qvn_harness_negative_packets(struct qvn_harness *harness);

/** @return What usb_submit_urb answers to an isochronous URB whose two packets together outsize its buffer. */
int qvn_harness_packets_past_buffer(struct qvn_harness *harness);

/** @return What usb_submit_urb answers to a bulk URB that names a negative length. */
int qvn_harness_negative_length(struct qvn_harness *harness);

/**
 * Makes a device whose second setting alone holds an endpoint, and selects a setting with usb_set_interface.
 *
 * @return 1 when usb_pipe_endpoint then finds the endpoint, 0 when it does not, or the errno of the selection.
 */
int qvn_harness_endpoint_after_selecting(struct qvn_usb_transport *transport, uint8_t alternate);

/** @return The name of an errno value of the hosted drivers, "0" for success, or "?". */
const char *qvn_harness_errno(int error);

#ifdef __cplusplus
}
#endif

#endif
