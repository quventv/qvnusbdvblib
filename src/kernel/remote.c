/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Remote controls are not offered. The drivers register one while probing and refuse the device when that
 * fails, so a device is taken, kept and released, and nothing is ever delivered through it.
 */

#include <linux/input.h>
#include <media/rc-core.h>

struct input_dev *
input_allocate_device(void)
{
	return (kzalloc(sizeof(struct input_dev), GFP_KERNEL));
}

void
input_free_device(struct input_dev *dev)
{
	kfree(dev);
}

int
input_register_device(struct input_dev *dev)
{
	return (0);
}

/* As in Linux, unregistering releases the device. */
void
input_unregister_device(struct input_dev *dev)
{
	kfree(dev);
}

void
input_event(struct input_dev *dev, unsigned int type, unsigned int code, int value)
{
}

int
input_scancode_to_scalar(const struct input_keymap_entry *ke, unsigned int *scancode)
{
	return (-EINVAL);
}

struct rc_dev *
rc_allocate_device(enum rc_driver_type type)
{
	struct rc_dev *dev = kzalloc(sizeof(*dev), GFP_KERNEL);

	if (dev != nullptr)
		dev->driver_type = type;
	return (dev);
}

void
rc_free_device(struct rc_dev *dev)
{
	kfree(dev);
}

int
rc_register_device(struct rc_dev *dev)
{
	return (0);
}

void
rc_unregister_device(struct rc_dev *dev)
{
	kfree(dev);
}

void
rc_keydown(struct rc_dev *dev, enum rc_proto protocol, u64 scancode, u8 toggle)
{
}

void
rc_keyup(struct rc_dev *dev)
{
}

void
rc_repeat(struct rc_dev *dev)
{
}

int
ir_raw_event_store(struct rc_dev *dev, struct ir_raw_event *ev)
{
	return (0);
}

void
ir_raw_event_handle(struct rc_dev *dev)
{
}
