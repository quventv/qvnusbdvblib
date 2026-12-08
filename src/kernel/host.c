/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * What webcamd's daemon and its CUSE file layer gave the shim, for a host that has neither,
 * and the two em28xx services that are not built.
 */

#include <qvnusbdvb/firmware.h>
#include <qvnusbdvb/kernel.h>

#include <linux/idr.h>
#include <media/tveeprom.h>

#include "em28xx.h"

unsigned long PAGE_SIZE;
unsigned long PAGE_MASK;
unsigned char PAGE_SHIFT;

void
qvn_kernel_start(const char *firmware_directory)
{
	static int started;

	if (started)
		return;
	qvn_firmware_configure(firmware_directory);
	PAGE_SIZE = getpagesize();
	PAGE_MASK = ~(PAGE_SIZE - 1);
	for (PAGE_SHIFT = 0; (1UL << PAGE_SHIFT) != PAGE_SIZE; PAGE_SHIFT++)
		;
	/* The order of webcamd's main: without the cache, the ID allocator gets one byte per node. */
	thread_init();
	idr_init_cache();
	linux_parm();
	linux_init();
	linux_late();
	started = 1;
}

/* Drivers and callers share one address space. */
unsigned long
copy_from_user(void *to, const void *from, unsigned long n)
{
	memcpy(to, from, n);
	return (0);
}

unsigned long
copy_to_user(void *to, const void *from, unsigned long n)
{
	memcpy(to, from, n);
	return (0);
}

void *
malloc_vm(size_t size)
{
	return (malloc(size));
}

void
free_vm(void *ptr)
{
	free(ptr);
}

int
check_signal(void)
{
	return (thread_got_stopping() == 0);
}

/* webcamd's file layer asks for it to map memory into a CUSE client, which cannot happen here. */
struct cdev_handle *
get_current_cdev_handle(void)
{
	return (NULL);
}

/* There is no device node to poll. */
void
poll_wakeup_internal(void)
{
}

int
em28xx_detect_sensor(struct em28xx *dev)
{
	printk(KERN_ERR "qvnusbdvb: camera sensors are not built\n");
	return (-ENODEV);
}

void
tveeprom_hauppauge_analog(struct tveeprom *tvee, unsigned char *eeprom_data)
{
	printk(KERN_ERR "qvnusbdvb: the Hauppauge EEPROM reader is not built\n");
	memset(tvee, 0, sizeof(*tvee));
}

int
qvn_printk(const char *format, ...)
{
	char line[512];
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (length > 0)
		qvn_kernel_message(line);
	return (length);
}
