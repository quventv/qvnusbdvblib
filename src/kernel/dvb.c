/* SPDX-License-Identifier: GPL-2.0-only */
/* The calls a Linux program makes on the frontend, demux and DVR files, over webcamd's file layer. */

#include <qvnusbdvb/dvb.h>

#include <cuse.h>
#include <linux/dvb/dmx.h>
#include <linux_file.h>
#include <media/dvb_frontend.h>
#include <media/dvbdev.h>

/* The command numbers of the frontend use a name the header keeps for programs and dvb-core. */
typedef enum fe_status fe_status_t;

/* The PID that asks a demux for every packet. */
#define QVN_WHOLE_MULTIPLEX 0x2000
#define QVN_FILE_FLAGS (CUSE_FFLAG_READ | CUSE_FFLAG_WRITE | CUSE_FFLAG_NONBLOCK)
/* webcamd numbers a device file by its kind, then its adapter and index. */
#define QVN_FIRST(kind) ((kind) * F_V4B_SUBDEV_MAX * F_V4B_SUBSUBDEV_MAX)

struct qvn_tuner {
	struct cdev_handle *frontend;
	struct cdev_handle *demux;
	struct cdev_handle *dvr;
	char name[128];
	/* One bit for each qvn_delivery the frontend lists. */
	unsigned int receives;
};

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

static int
qvn_control(struct cdev_handle *file, unsigned int command, void *argument)
{
	return (linux_ioctl(file, QVN_FILE_FLAGS, command, argument));
}

struct qvn_tuner *
qvn_tuner_open(void)
{
	struct qvn_tuner *tuner = kzalloc(sizeof(*tuner), GFP_KERNEL);
	struct dvb_frontend_info info = {};
	struct dtv_property systems = { .cmd = DTV_ENUM_DELSYS };
	struct dtv_properties listing = { .num = 1, .props = &systems };
	u32 i;

	if (tuner == NULL)
		return (NULL);
	tuner->frontend = linux_open(QVN_FIRST(F_V4B_DVB_FRONTEND), O_RDWR | O_NONBLOCK);
	tuner->demux = linux_open(QVN_FIRST(F_V4B_DVB_DEMUX), O_RDWR | O_NONBLOCK);
	tuner->dvr = linux_open(QVN_FIRST(F_V4B_DVB_DVR), O_RDONLY | O_NONBLOCK);
	if (tuner->frontend == NULL || tuner->demux == NULL || tuner->dvr == NULL ||
	    qvn_control(tuner->frontend, FE_GET_INFO, &info) != 0 ||
	    qvn_control(tuner->frontend, FE_GET_PROPERTY, &listing) != 0) {
		qvn_tuner_close(tuner);
		return (NULL);
	}
	strlcpy(tuner->name, info.name, sizeof(tuner->name));
	for (i = 0; i < systems.u.buffer.len && i < sizeof(systems.u.buffer.data); i++) {
		if (systems.u.buffer.data[i] == SYS_DVBT)
			tuner->receives |= 1U << QVN_DELIVERY_DVBT;
		else if (systems.u.buffer.data[i] == SYS_DVBT2)
			tuner->receives |= 1U << QVN_DELIVERY_DVBT2;
	}
	return (tuner);
}

void
qvn_tuner_close(struct qvn_tuner *tuner)
{
	if (tuner == NULL)
		return;
	linux_close(tuner->dvr);
	linux_close(tuner->demux);
	linux_close(tuner->frontend);
	/*
	 * With nobody holding the frontend its thread ends by itself, and it clears dvb-core's pointer to it
	 * before it is done. Released now, the device could be freed under the thread, so it is waited for.
	 * This process binds one device, so every kernel thread is that one.
	 */
	if (kthread_wait_all(5000) != 0)
		printk(KERN_ERR "qvnusbdvb: the frontend thread did not end\n");
	kfree(tuner);
}

const char *
qvn_tuner_name(const struct qvn_tuner *tuner)
{
	return (tuner->name);
}

int
qvn_tuner_receives(const struct qvn_tuner *tuner, enum qvn_delivery delivery)
{
	return ((tuner->receives & (1U << delivery)) != 0);
}

enum qvn_dvb_result
qvn_tuner_tune(struct qvn_tuner *tuner, enum qvn_delivery delivery, uint32_t frequency_hz, uint32_t bandwidth_hz,
    const uint8_t *plp)
{
	struct dtv_property properties[6] = {
		{ .cmd = DTV_CLEAR },
		{ .cmd = DTV_DELIVERY_SYSTEM, .u.data = delivery == QVN_DELIVERY_DVBT2 ? SYS_DVBT2 : SYS_DVBT },
		{ .cmd = DTV_FREQUENCY, .u.data = frequency_hz },
		{ .cmd = DTV_BANDWIDTH_HZ, .u.data = bandwidth_hz },
	};
	struct dtv_properties request = { .num = 4, .props = properties };
	struct dmx_pes_filter_params filter = {
		.pid = QVN_WHOLE_MULTIPLEX,
		.input = DMX_IN_FRONTEND,
		.output = DMX_OUT_TS_TAP,
		.pes_type = DMX_PES_OTHER,
		.flags = DMX_IMMEDIATE_START,
	};
	int error;

	/* DTV_CLEAR leaves no pipe named, which is the demodulator's own choice. */
	if (plp != NULL)
		properties[request.num++] = (struct dtv_property){ .cmd = DTV_STREAM_ID, .u.data = *plp };
	properties[request.num++] = (struct dtv_property){ .cmd = DTV_TUNE };

	qvn_tuner_stop(tuner);
	error = qvn_control(tuner->frontend, FE_SET_PROPERTY, &request);
	if (error == 0)
		error = qvn_control(tuner->demux, DMX_SET_PES_FILTER, &filter);
	return (qvn_result_of(error));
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
	if (frontend->ops.read_status != NULL)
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
static int
qvn_decibels(const struct dtv_fe_stats *statistic, int64_t *value)
{
	if (statistic->len == 0 || statistic->stat[0].scale != FE_SCALE_DECIBEL)
		return (0);
	*value = statistic->stat[0].svalue;
	return (1);
}

enum qvn_dvb_result
qvn_tuner_measures(struct qvn_tuner *tuner, struct qvn_measures *measures)
{
	struct dtv_property properties[2] = {
		{ .cmd = DTV_STAT_SIGNAL_STRENGTH },
		{ .cmd = DTV_STAT_CNR },
	};
	struct dtv_properties request = { .num = 2, .props = properties };
	int error = qvn_control(tuner->frontend, FE_GET_PROPERTY, &request);

	*measures = (struct qvn_measures){ 0 };
	if (error == 0) {
		measures->has_strength = qvn_decibels(&properties[0].u.st, &measures->strength_mdbm);
		measures->has_cnr = qvn_decibels(&properties[1].u.st, &measures->cnr_mdb);
	}
	return (qvn_result_of(error));
}

enum qvn_dvb_result
qvn_tuner_read(struct qvn_tuner *tuner, uint8_t *data, size_t capacity, size_t *length, int *overflowed)
{
	ssize_t count = linux_read(tuner->dvr, QVN_FILE_FLAGS, (char *)data, capacity);

	*length = 0;
	if (count >= 0) {
		*length = count;
		return (QVN_DVB_OK);
	}
	if (count == -EOVERFLOW) {
		*overflowed = 1;
		return (QVN_DVB_OK);
	}
	if (count == -EAGAIN || count == -EWOULDBLOCK)
		return (QVN_DVB_OK);
	return (qvn_result_of(count));
}

void
qvn_tuner_stop(struct qvn_tuner *tuner)
{
	char unread[188 * 32];
	ssize_t count;

	/* Stopping an idle demux is not an error worth reporting. */
	qvn_control(tuner->demux, DMX_STOP, NULL);
	/* dvb-core keeps what was not read, which would reach the reader of the next multiplex. */
	do
		count = linux_read(tuner->dvr, QVN_FILE_FLAGS, unread, sizeof(unread));
	while (count > 0 || count == -EOVERFLOW);
}
