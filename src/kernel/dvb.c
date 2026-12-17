/* SPDX-License-Identifier: GPL-2.0-only */
/* The calls a Linux program makes on the frontend, demux and DVR files, over webcamd's file layer. */

#include <stdckdint.h>

#include <qvnusbdvb/dvb.h>

#include <cuse.h>
#include <linux/dvb/dmx.h>
#include <linux_file.h>
#include <media/dvb_frontend.h>
#include <media/dvbdev.h>

/* The command numbers of the frontend use a name the header keeps for programs and dvb-core. */
typedef enum fe_status fe_status_t;

/* How long closing the tuner waits for the thread of the frontend to end, in milliseconds. */
constexpr int QVN_FRONTEND_END_MS = 5000;
/* The size of a transport packet, and how many a stop discards at a time. */
constexpr size_t QVN_PACKET_SIZE = 188;
constexpr size_t QVN_DISCARD_PACKETS = 32;
/* The statistics one measure reads: strength, noise ratio, error blocks and all blocks. */
constexpr int QVN_MEASURED_STATISTICS = 4;
/* The whole of a percentage. */
constexpr uint64_t QVN_PERCENT = 100;

/* The PID that asks a demux for every packet. */
constexpr uint16_t QVN_WHOLE_MULTIPLEX = 0x2000;
constexpr int QVN_FILE_FLAGS = CUSE_FFLAG_READ | CUSE_FFLAG_WRITE | CUSE_FFLAG_NONBLOCK;
/* webcamd numbers a device file by its kind, then its adapter and index. */
#define QVN_FIRST(kind) ((kind) * F_V4B_SUBDEV_MAX * F_V4B_SUBSUBDEV_MAX)

struct qvn_tuner {
	/* The frontend device file. */
	struct cdev_handle *frontend;
	/* The demux device file. */
	struct cdev_handle *demux;
	/* The device file the transport packets are read from. */
	struct cdev_handle *dvr;
	/* The name the frontend gives itself. */
	char name[128];
	/* One bit for each qvn_delivery the frontend lists. */
	unsigned int receives;
	/* What the frontend reported when the tuner was opened. */
	struct qvn_capabilities capabilities;
	/* The block counters of the previous measure, from which the quality is taken. */
	uint64_t blocks_total;
	uint64_t blocks_error;
	/* Whether the counters above were read by the previous measure. */
	bool blocks_known;
};

/* Each delivery system the library tunes, with the number the kernel gives it. */
static const struct {
	enum qvn_delivery delivery;
	uint32_t system;
} qvn_systems[] = {
	{ QVN_DELIVERY_DVBT, SYS_DVBT },
	{ QVN_DELIVERY_DVBT2, SYS_DVBT2 },
	{ QVN_DELIVERY_DVBC, SYS_DVBC_ANNEX_A },
};

constexpr size_t QVN_SYSTEM_COUNT = sizeof(qvn_systems) / sizeof(qvn_systems[0]);

/* Maps the answer of a call on a device file to the result the library gives. */
static enum qvn_dvb_result
qvn_result_of(int error)
{
	if (error >= 0)
		return (QVN_DVB_OK);
	if (error == -ENODEV || error == -ESHUTDOWN)
		return (QVN_DVB_REMOVED);
	if (error == -EAGAIN)
		return (QVN_DVB_NOT_READY);
	printk(KERN_ERR "qvnusbdvb: the tuner answered %d\n", error);
	return (QVN_DVB_FAILED);
}

/* Makes an ioctl on a device file. */
static int
qvn_control(struct cdev_handle *file, unsigned int command, void *argument)
{
	return (linux_ioctl(file, QVN_FILE_FLAGS, command, argument));
}

/* Opens the device files and reads what the frontend says; answers the step that failed, or NULL. */
static const char *
qvn_tuner_attach(struct qvn_tuner *tuner, struct dvb_frontend_info *info, struct dtv_properties *listing)
{
	tuner->frontend = linux_open(QVN_FIRST(F_V4B_DVB_FRONTEND), O_RDWR | O_NONBLOCK);
	if (tuner->frontend == nullptr)
		return ("frontend");
	tuner->demux = linux_open(QVN_FIRST(F_V4B_DVB_DEMUX), O_RDWR | O_NONBLOCK);
	if (tuner->demux == nullptr)
		return ("demux");
	tuner->dvr = linux_open(QVN_FIRST(F_V4B_DVB_DVR), O_RDONLY | O_NONBLOCK);
	if (tuner->dvr == nullptr)
		return ("dvr");
	if (qvn_control(tuner->frontend, FE_GET_INFO, info) != 0)
		return ("frontend information");
	if (qvn_control(tuner->frontend, FE_GET_PROPERTY, listing) != 0)
		return ("delivery systems");
	return (nullptr);
}

struct qvn_tuner *
qvn_tuner_open(void)
{
	struct qvn_tuner *tuner = kzalloc(sizeof(*tuner), GFP_KERNEL);
	struct dvb_frontend_info info = {};
	struct dtv_property systems = { .cmd = DTV_ENUM_DELSYS };
	struct dtv_properties listing = { .num = 1, .props = &systems };
	const char *failed;
	u32 i;
	size_t row;

	if (tuner == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory for the tuner\n");
		return (nullptr);
	}
	failed = qvn_tuner_attach(tuner, &info, &listing);
	if (failed != nullptr) {
		printk(KERN_ERR "qvnusbdvb: the tuner could not be opened at its %s\n", failed);
		qvn_tuner_close(tuner);
		return (nullptr);
	}
	strlcpy(tuner->name, info.name, sizeof(tuner->name));
	tuner->capabilities = (struct qvn_capabilities){
		.frequency_min_hz = info.frequency_min,
		.frequency_max_hz = info.frequency_max,
		.symbol_rate_min = info.symbol_rate_min,
		.symbol_rate_max = info.symbol_rate_max,
		.multiple_stream = (info.caps & FE_CAN_MULTISTREAM) != 0,
		.fec_auto = (info.caps & FE_CAN_FEC_AUTO) != 0,
	};
	for (i = 0; i < systems.u.buffer.len && i < sizeof(systems.u.buffer.data); i++) {
		for (row = 0; row < QVN_SYSTEM_COUNT; row++) {
			if (systems.u.buffer.data[i] == qvn_systems[row].system)
				tuner->receives |= 1U << qvn_systems[row].delivery;
		}
	}
	return (tuner);
}

void
qvn_tuner_close(struct qvn_tuner *tuner)
{
	if (tuner == nullptr)
		return;
	/* A tuner that failed to open holds only the files it reached. */
	if (tuner->dvr != nullptr)
		linux_close(tuner->dvr);
	if (tuner->demux != nullptr)
		linux_close(tuner->demux);
	if (tuner->frontend != nullptr)
		linux_close(tuner->frontend);
	/*
	 * With nobody holding the frontend its thread ends by itself, and it clears dvb-core's pointer to it
	 * before it is done. Released now, the device could be freed under the thread, so it is waited for.
	 * This process binds one device, so every kernel thread is that one.
	 */
	if (kthread_wait_all(QVN_FRONTEND_END_MS) != 0)
		printk(KERN_ERR "qvnusbdvb: the frontend thread did not end\n");
	kfree(tuner);
}

const char *
qvn_tuner_name(const struct qvn_tuner *tuner)
{
	return (tuner->name);
}

bool
qvn_tuner_receives(const struct qvn_tuner *tuner, enum qvn_delivery delivery)
{
	return ((tuner->receives & (1U << delivery)) != 0);
}

void
qvn_tuner_capabilities(const struct qvn_tuner *tuner, struct qvn_capabilities *capabilities)
{
	*capabilities = tuner->capabilities;
}

/* The most properties one tuning sets. */
constexpr uint32_t QVN_TUNE_PROPERTIES = 12;

/* The properties of one tuning, with the count and whether one did not fit. */
struct qvn_properties {
	struct dtv_property items[QVN_TUNE_PROPERTIES];
	uint32_t count;
	bool overflowed;
};

/* Adds a property to a tuning; one that does not fit is counted as an overflow. */
static void
qvn_add(struct qvn_properties *list, uint32_t command, uint32_t data)
{
	if (list->count >= QVN_TUNE_PROPERTIES) {
		list->overflowed = true;
		return;
	}
	list->items[list->count++] = (struct dtv_property){ .cmd = command, .u.data = data };
}

/* Every delivery system is in the table, so a miss cannot happen. */
static uint32_t
qvn_system_of(enum qvn_delivery delivery)
{
	size_t row;

	for (row = 0; row < QVN_SYSTEM_COUNT; row++) {
		if (qvn_systems[row].delivery == delivery)
			return (qvn_systems[row].system);
	}
	__builtin_unreachable();
}

/* Starts the properties of a tuning: the system and the centre frequency. */
static void
qvn_begin(struct qvn_properties *list, enum qvn_delivery delivery, uint32_t frequency_hz)
{
	qvn_add(list, DTV_CLEAR, 0);
	qvn_add(list, DTV_DELIVERY_SYSTEM, qvn_system_of(delivery));
	qvn_add(list, DTV_FREQUENCY, frequency_hz);
}

/* Sets the properties and asks the demux for the whole multiplex. */
static enum qvn_dvb_result
qvn_tune(struct qvn_tuner *tuner, struct qvn_properties *list)
{
	struct dtv_properties request = { .num = list->count, .props = list->items };
	struct dmx_pes_filter_params filter = {
		.pid = QVN_WHOLE_MULTIPLEX,
		.input = DMX_IN_FRONTEND,
		.output = DMX_OUT_TS_TAP,
		.pes_type = DMX_PES_OTHER,
		.flags = DMX_IMMEDIATE_START,
	};
	int error;

	if (list->overflowed) {
		printk(KERN_ERR "qvnusbdvb: a tuning has more than %u properties\n", QVN_TUNE_PROPERTIES);
		return (QVN_DVB_FAILED);
	}
	qvn_tuner_stop(tuner);
	tuner->blocks_known = false;
	error = qvn_control(tuner->frontend, FE_SET_PROPERTY, &request);
	if (error == 0)
		error = qvn_control(tuner->demux, DMX_SET_PES_FILTER, &filter);
	return (qvn_result_of(error));
}

enum qvn_dvb_result
qvn_tuner_tune_terrestrial(struct qvn_tuner *tuner, enum qvn_delivery delivery, uint32_t frequency_hz,
    uint32_t bandwidth_hz, const uint8_t *plp)
{
	struct qvn_properties list = { 0 };

	qvn_begin(&list, delivery, frequency_hz);
	qvn_add(&list, DTV_BANDWIDTH_HZ, bandwidth_hz);
	/* DTV_CLEAR leaves no pipe named, which is the demodulator's own choice. */
	if (plp != nullptr)
		qvn_add(&list, DTV_STREAM_ID, *plp);
	qvn_add(&list, DTV_TUNE, 0);
	return (qvn_tune(tuner, &list));
}

enum qvn_dvb_result
qvn_tuner_tune_cable(struct qvn_tuner *tuner, uint32_t frequency_hz, uint32_t symbol_rate)
{
	struct qvn_properties list = { 0 };

	qvn_begin(&list, QVN_DELIVERY_DVBC, frequency_hz);
	/* A cable carrier is told by its symbol rate; the rest is the demodulator's own detection. */
	qvn_add(&list, DTV_SYMBOL_RATE, symbol_rate);
	qvn_add(&list, DTV_MODULATION, QAM_AUTO);
	qvn_add(&list, DTV_INNER_FEC, FEC_AUTO);
	qvn_add(&list, DTV_INVERSION, INVERSION_AUTO);
	qvn_add(&list, DTV_TUNE, 0);
	return (qvn_tune(tuner, &list));
}

enum qvn_dvb_result
qvn_tuner_signal(struct qvn_tuner *tuner, enum qvn_signal *signal)
{
	/* The file's private data is the dvb_device, whose private data is the frontend. */
	struct dvb_device *device = tuner->frontend->fixed_file.private_data;
	struct dvb_frontend *frontend = device->priv;
	enum fe_status status = 0;
	int error = 0;

	/*
	 * After a failed start dvb-core answers FE_READ_STATUS with "no signal", so the demodulator is asked
	 * first whether it runs at all.
	 */
	if (frontend->ops.read_status != nullptr)
		error = frontend->ops.read_status(frontend, &status);
	if (error == 0)
		error = qvn_control(tuner->frontend, FE_READ_STATUS, &status);

	if (error == 0) {
		*signal = (status & FE_HAS_LOCK) ? QVN_SIGNAL_LOCKED :
		    (status & FE_HAS_CARRIER) ? QVN_SIGNAL_CARRIER : QVN_SIGNAL_NONE;
	}
	return (qvn_result_of(error));
}

/* A statistic is told only in decibels: a relative counter has no portable meaning. */
static bool
qvn_decibels(const struct dtv_fe_stats *statistic, int64_t *value)
{
	if (statistic->len == 0 || statistic->stat[0].scale != FE_SCALE_DECIBEL)
		return (false);
	*value = statistic->stat[0].svalue;
	return (true);
}

/* A counter is taken only as a count of events. */
static bool
qvn_counter(const struct dtv_fe_stats *statistic, uint64_t *value)
{
	if (statistic->len == 0 || statistic->stat[0].scale != FE_SCALE_COUNTER)
		return (false);
	*value = statistic->stat[0].uvalue;
	return (true);
}

/* The share of blocks without an error left since the previous measure; the counters are kept for the next. */
static void
qvn_quality(struct qvn_tuner *tuner, const struct dtv_property *errors, const struct dtv_property *total,
    struct qvn_measures *measures)
{
	uint64_t error_blocks, all_blocks;

	if (!qvn_counter(&errors->u.st, &error_blocks) || !qvn_counter(&total->u.st, &all_blocks)) {
		tuner->blocks_known = false;
		return;
	}
	if (tuner->blocks_known && all_blocks > tuner->blocks_total && error_blocks >= tuner->blocks_error) {
		uint64_t blocks = all_blocks - tuner->blocks_total;
		uint64_t bad = error_blocks - tuner->blocks_error;
		uint64_t scaled;

		if (bad > blocks)
			bad = blocks;
		/* Counts too large to scale are compared per hundredth of the blocks. */
		if (ckd_mul(&scaled, bad, QVN_PERCENT) || ckd_add(&scaled, scaled, blocks / 2))
			measures->quality_percent = (uint8_t)(QVN_PERCENT - bad / (blocks / QVN_PERCENT));
		else
			measures->quality_percent = (uint8_t)(QVN_PERCENT - scaled / blocks);
		measures->has_quality = true;
	}
	tuner->blocks_known = true;
	tuner->blocks_total = all_blocks;
	tuner->blocks_error = error_blocks;
}

enum qvn_dvb_result
qvn_tuner_measures(struct qvn_tuner *tuner, struct qvn_measures *measures)
{
	struct dtv_property properties[QVN_MEASURED_STATISTICS] = {
		{ .cmd = DTV_STAT_SIGNAL_STRENGTH },
		{ .cmd = DTV_STAT_CNR },
		{ .cmd = DTV_STAT_ERROR_BLOCK_COUNT },
		{ .cmd = DTV_STAT_TOTAL_BLOCK_COUNT },
	};
	struct dtv_properties request = { .num = QVN_MEASURED_STATISTICS, .props = properties };
	int error = qvn_control(tuner->frontend, FE_GET_PROPERTY, &request);

	*measures = (struct qvn_measures){ 0 };
	if (error == 0) {
		measures->has_strength = qvn_decibels(&properties[0].u.st, &measures->strength_mdbm);
		measures->has_cnr = qvn_decibels(&properties[1].u.st, &measures->cnr_mdb);
		qvn_quality(tuner, &properties[2], &properties[3], measures);
	}
	return (qvn_result_of(error));
}

enum qvn_dvb_result
qvn_tuner_read(struct qvn_tuner *tuner, uint8_t *data, size_t capacity, size_t *length, bool *overflowed)
{
	ssize_t count = linux_read(tuner->dvr, QVN_FILE_FLAGS, (char *)data, capacity);

	*length = 0;
	*overflowed = false;
	if (count >= 0) {
		*length = count;
		return (QVN_DVB_OK);
	}
	if (count == -EOVERFLOW) {
		*overflowed = true;
		return (QVN_DVB_OK);
	}
	if (count == -EAGAIN || count == -EWOULDBLOCK)
		return (QVN_DVB_OK);
	return (qvn_result_of(count));
}

void
qvn_tuner_stop(struct qvn_tuner *tuner)
{
	char unread[QVN_PACKET_SIZE * QVN_DISCARD_PACKETS];
	ssize_t count;

	/* Stopping an idle demux is not an error worth reporting. */
	qvn_control(tuner->demux, DMX_STOP, nullptr);
	/* dvb-core keeps what was not read, which would reach the reader of the next multiplex. */
	do
		count = linux_read(tuner->dvr, QVN_FILE_FLAGS, unread, sizeof(unread));
	while (count > 0 || count == -EOVERFLOW);
}
