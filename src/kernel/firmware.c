/* SPDX-License-Identifier: GPL-2.0-only */
/* The firmware calls of the hosted drivers, over qvnusbdvb/firmware.h. */

#include <qvnusbdvb/firmware.h>

int
request_firmware(const struct firmware **ppfw, const char *name, struct device *device)
{
	struct firmware *fw;
	uint8_t *data = NULL;
	size_t size = 0;

	/* Drivers release the pointer on their error paths too. */
	*ppfw = NULL;
	switch (qvn_firmware_read(name, &data, &size)) {
	case QVN_FIRMWARE_OK:
		break;
	case QVN_FIRMWARE_ABSENT:
		return (-ENOENT);
	case QVN_FIRMWARE_UNUSABLE:
		return (-EINVAL);
	}
	fw = kzalloc(sizeof(*fw), GFP_KERNEL);
	if (fw == NULL) {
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
	if (fw == NULL)
		return;
	free((void *)fw->data);
	kfree(fw);
}

/* A request answered later, off the caller's stack. */
struct qvn_firmware_request {
	struct work_struct work;
	struct device *device;
	void *context;
	firmware_cb_t *cont;
	char name[128];
};

static void
qvn_firmware_answer(struct work_struct *work)
{
	struct qvn_firmware_request *request = container_of(work, struct qvn_firmware_request, work);
	const struct firmware *fw = NULL;

	/* A request that fails is answered with no firmware, as Linux does. */
	if (request_firmware(&fw, request->name, request->device) != 0)
		fw = NULL;
	request->cont(fw, request->context);
	kfree(request);
}

/* The callback runs from a work queue, because a probe may still hold what the callback takes. */
int
request_firmware_nowait(struct module *module, bool uevent, const char *name, struct device *device, gfp_t gfp,
    void *context, firmware_cb_t *cont)
{
	struct qvn_firmware_request *request;

	if (name == NULL || cont == NULL || strlen(name) >= sizeof(request->name))
		return (-EINVAL);
	request = kzalloc(sizeof(*request), gfp);
	if (request == NULL)
		return (-ENOMEM);
	strlcpy(request->name, name, sizeof(request->name));
	request->device = device;
	request->context = context;
	request->cont = cont;
	INIT_WORK(&request->work, qvn_firmware_answer);
	schedule_work(&request->work);
	return (0);
}
