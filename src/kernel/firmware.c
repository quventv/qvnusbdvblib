/* SPDX-License-Identifier: GPL-2.0-only */
/* The firmware calls of the hosted drivers, over qvnusbdvb/firmware.h. */

#include <qvnusbdvb/firmware.h>

int
request_firmware(const struct firmware **ppfw, const char *name, struct device *device)
{
	struct firmware *fw;
	uint8_t *data = nullptr;
	size_t size = 0;

	/* Drivers release the pointer on their error paths too. */
	*ppfw = nullptr;
	switch (qvn_firmware_read(name, &data, &size)) {
	case QVN_FIRMWARE_OK:
		break;
	case QVN_FIRMWARE_ABSENT:
		return (-ENOENT);
	case QVN_FIRMWARE_UNUSABLE:
		return (-EINVAL);
	}
	fw = kzalloc(sizeof(*fw), GFP_KERNEL);
	if (fw == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory for a firmware of %zu bytes\n", size);
		free(data);
		return (-ENOMEM);
	}
	fw->data = data;
	fw->size = size;
	*ppfw = fw;
	return (0);
}

void
release_firmware(const struct firmware *fw)
{
	if (fw == nullptr)
		return;
	free((void *)fw->data);
	kfree(fw);
}

/* The longest name of a firmware file, with its terminator. */
constexpr size_t QVN_FIRMWARE_NAME_BYTES = 128;

/* A request answered later, off the caller's stack. */
struct qvn_firmware_request {
	/* The work that answers the request. */
	struct work_struct work;
	/* The device the firmware is for. */
	struct device *device;
	/* Passed to the callback. */
	void *context;
	/* The callback that takes the firmware, or NULL for none. */
	firmware_cb_t *cont;
	/* The name of the file asked for. */
	char name[QVN_FIRMWARE_NAME_BYTES];
};

static void
qvn_firmware_answer(struct work_struct *work)
{
	struct qvn_firmware_request *request = container_of(work, struct qvn_firmware_request, work);
	const struct firmware *fw = nullptr;

	/* A request that fails is answered with no firmware, as Linux does. */
	const int error = request_firmware(&fw, request->name, request->device);

	if (error != 0) {
		printk(KERN_DEBUG "qvnusbdvb: a firmware asked for later was not read: %d\n", error);
		fw = nullptr;
	}
	request->cont(fw, request->context);
	kfree(request);
}

/* The callback runs from a work queue, because a probe may still hold what the callback takes. */
int
request_firmware_nowait(struct module *module, bool uevent, const char *name, struct device *device, gfp_t gfp,
    void *context, firmware_cb_t *cont)
{
	struct qvn_firmware_request *request;

	if (name == nullptr || cont == nullptr || strlen(name) >= sizeof(request->name)) {
		printk(KERN_ERR "qvnusbdvb: a firmware request names no usable file or no receiver\n");
		return (-EINVAL);
	}
	request = kzalloc(sizeof(*request), gfp);
	if (request == nullptr) {
		printk(KERN_ERR "qvnusbdvb: no memory to request a firmware\n");
		return (-ENOMEM);
	}
	strlcpy(request->name, name, sizeof(request->name));
	request->device = device;
	request->context = context;
	request->cont = cont;
	INIT_WORK(&request->work, qvn_firmware_answer);
	schedule_work(&request->work);
	return (0);
}
