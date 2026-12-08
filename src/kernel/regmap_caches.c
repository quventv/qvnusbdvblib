/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * No hosted driver keeps a register cache, and the maple tree one of them stands on is not built.
 * regcache_init() refuses an entry with no read callback, so a driver that asked for a cache would fail
 * its probe rather than run without one.
 */

#include "internal.h"

struct regcache_ops regcache_rbtree_ops = {.type = REGCACHE_RBTREE, .name = "rbtree"};
struct regcache_ops regcache_maple_ops = {.type = REGCACHE_MAPLE, .name = "maple"};
struct regcache_ops regcache_flat_ops = {.type = REGCACHE_FLAT, .name = "flat"};
struct regcache_ops regcache_flat_sparse_ops = {.type = REGCACHE_FLAT_S, .name = "flat-sparse"};
