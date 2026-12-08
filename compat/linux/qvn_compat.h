/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Forced into every kernel source after webcamd_global.h.
 * It adds what Linux 7.3 uses and webcamd, last aligned with Linux in 2023, does not provide.
 */

#ifndef QVN_COMPAT_H
#define QVN_COMPAT_H

/* FreeBSD clock identifiers. */
#define CLOCK_REALTIME_FAST CLOCK_REALTIME
#define CLOCK_MONOTONIC_FAST CLOCK_MONOTONIC
#define CLOCK_UPTIME CLOCK_UPTIME_RAW
#define CLOCK_UPTIME_FAST CLOCK_UPTIME_RAW

/* Helpers of <linux/compiler.h> and <linux/build_bug.h>, which webcamd replaces with empty files. */
#ifndef __PASTE
#define __QVN_PASTE(a, b) a##b
#define __PASTE(a, b) __QVN_PASTE(a, b)
#endif
#ifndef __UNIQUE_ID
#define __UNIQUE_ID(prefix) __PASTE(__PASTE(__UNIQUE_ID_, prefix), __COUNTER__)
#endif
#ifndef statically_true
#define statically_true(x) (__builtin_constant_p(x) && (x))
#endif
#ifndef BUILD_BUG_ON_ZERO
#define BUILD_BUG_ON_ZERO(e) ((int)(sizeof(struct { int : (-!!(e)); })))
#endif
#ifndef BUILD_BUG_ON_MSG
#define BUILD_BUG_ON_MSG(cond, msg) _Static_assert(!__builtin_choose_expr(__builtin_constant_p(cond), (cond), 0), msg)
#endif
#ifndef __must_be_array
#define __must_be_array(a) BUILD_BUG_ON_ZERO(__builtin_types_compatible_p(__typeof__(a), __typeof__(&(a)[0])))
#endif

/* <linux/compiler_types.h> makes auto deduce the type before C23; without it gnu11 reads int. */
#define auto __auto_type

#define NUMA_NO_NODE (-1)

/* Typed allocation helpers. */
#define kzalloc_obj(p, ...) ((__typeof__(p) *)kzalloc(sizeof(__typeof__(p)), GFP_KERNEL))
#define kzalloc_objs(p, n, ...) ((__typeof__(p) *)kcalloc((n), sizeof(__typeof__(p)), GFP_KERNEL))

/* Scoped locking. */
#define __nonnull_args(...) __attribute__((__nonnull__(__VA_ARGS__)))
#define __no_context_analysis
#ifndef __cleanup
#define __cleanup(function) __attribute__((__cleanup__(function)))
#endif
#ifndef __must_check
#define __must_check __attribute__((__warn_unused_result__))
#endif
#include <linux/cleanup.h>
DEFINE_GUARD(mutex, struct mutex *, mutex_lock(_T), mutex_unlock(_T))

/* The media controller is not built; v4l2-device.h still reads these two members. */
struct media_request;
struct media_device_ops {
	void (*req_queue)(struct media_request *request);
};
struct media_device {
	const struct media_device_ops *ops;
};

/* Renamed timer calls. */
#define timer_container_of(var, timer, field) container_of(timer, __typeof__(*var), field)
#define timer_delete(timer) del_timer(timer)
#define timer_delete_sync(timer) del_timer_sync(timer)

/* Small helpers newer than the shim. */
#define is_signed_type(type) (((type)(-1)) < (type)1)
#define assign_bit(bit, address, value) ((value) ? set_bit((bit), (address)) : clear_bit((bit), (address)))
#define lockdep_assert_not_held(lock) ((void)(lock))
#define vmalloc_array(count, size) vmalloc(array_size((count), (size)))
#define memdup_array_user(source, count, size) memdup_user((source), array_size((count), (size)))
#define wait_event_freezable_timeout(queue, condition, timeout) wait_event_interruptible_timeout(queue, condition, timeout)

/* class_create lost its module argument; the shim itself still defines the old form. */
#ifndef QVN_SHIM_SOURCE
#define class_create(name) (class_create)(NULL, (name))
#endif

/* The blocking event read of dvb-core: poll, because webcamd has no per-waiter wake-up. */
#define wait_queue_entry wait_queue
#define init_waitqueue_entry(entry, task) ((void)(entry))
#define wait_woken(entry, mode, timeout) (msleep(10), (long)(timeout))

#endif
