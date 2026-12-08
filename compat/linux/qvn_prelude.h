/* SPDX-License-Identifier: GPL-2.0-only */
/* Forced before webcamd_global.h: Darwin takes its own names first, then Linux's are renamed away from them. */

#ifndef QVN_PRELUDE_H
#define QVN_PRELUDE_H

#include <sys/types.h>
/* Some drivers define a static function of their own named sleep. */
#define sleep qvn_libc_sleep
#include <unistd.h>
#undef sleep

/* Darwin already owns uuid_t. */
#define uuid_t qvn_linux_uuid_t

/* <linux/llist.h>, which webcamd_global.h includes, needs this before the rest of the compatibility layer. */
#define try_cmpxchg(pointer, expected, desired) \
	__atomic_compare_exchange_n((pointer), (expected), (desired), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)

#endif
