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
