/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * What webcamd's daemon and its CUSE file layer gave the shim, for a host that has neither.
 */

#include <qvnusbdvb/firmware.h>
#include <qvnusbdvb/kernel.h>

#include <linux/idr.h>
#include <media/v4l2-subdev.h>

/*
 * Tuner drivers call one another through v4l2_subdev_call, which prefers a checking wrapper when one is
 * set. The V4L2 core is not built, so none is and every call goes to the driver. An optimised build drops
 * the reference; a sanitized one keeps it.
 */
const struct v4l2_subdev_ops v4l2_subdev_call_wrappers;

/* The page of the host, which the drivers read as the page of the kernel; set when the kernel side starts. */
unsigned long PAGE_SIZE;
unsigned long PAGE_MASK;
unsigned char PAGE_SHIFT;

/* The longest line the kernel side writes at once; the rest of a longer one is dropped. */
constexpr size_t QVN_MESSAGE_BYTES = 512;

void
qvn_kernel_start(const char *firmware_directory)
{
	static bool started;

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
	started = true;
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
	return (nullptr);
}

/* There is no device node to poll. */
void
poll_wakeup_internal(void)
{
}

int
qvn_printk(const char *format, ...)
{
	char line[QVN_MESSAGE_BYTES];
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (length > 0)
		qvn_kernel_message(line);
	return (length);
}
