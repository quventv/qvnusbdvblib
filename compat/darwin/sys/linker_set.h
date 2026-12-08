/* SPDX-License-Identifier: GPL-2.0-only */
/* FreeBSD linker sets over Mach-O sections; ld64 synthesises the section$start and section$end symbols. */

#ifndef QVN_DARWIN_SYS_LINKER_SET_H
#define QVN_DARWIN_SYS_LINKER_SET_H

/* Entries must stay adjacent, so a sanitizer must not pad them. */
#define TEXT_SET(set, sym) \
	static const void *const __qvn_set_##set##_##sym \
	__attribute__((used, no_sanitize("address"), section("__DATA," #set))) = (const void *)&(sym)

#define SET_DECLARE(set, ptype) \
	extern ptype *__qvn_start_##set[] __asm("section$start$__DATA$" #set); \
	extern ptype *__qvn_stop_##set[] __asm("section$end$__DATA$" #set)

#define SET_BEGIN(set) (__qvn_start_##set)
#define SET_LIMIT(set) (__qvn_stop_##set)

#define SET_FOREACH(pvar, set) \
	for (pvar = SET_BEGIN(set); pvar < SET_LIMIT(set); pvar++)

#endif
