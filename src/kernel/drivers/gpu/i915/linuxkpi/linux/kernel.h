// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_LKPI_KERNEL_H
#define OS_LKPI_KERNEL_H
#include <linux/types.h>
#include "kernel/log.h"

#define OS_LKPI_COMPARE(a, b, op) __extension__ ({ \
	__auto_type _a = (a); __auto_type _b = (b); _a op _b ? _a : _b; })
#define min(a, b) OS_LKPI_COMPARE(a, b, <)
#define max(a, b) OS_LKPI_COMPARE(a, b, >)
#define WARN_ON(condition) __extension__ ({ \
	bool _warn = !!(condition); \
	if (_warn) klog("drm: " #condition "\n"); \
	_warn; })

static inline u64 mul_u32_u32(u32 a, u32 b) { return (u64)a * b; }
static inline u64 os_div_round_up(u64 n, u64 d) { return n / d + !!(n % d); }
#define DIV_ROUND_UP(n, d) ((__typeof__(n))os_div_round_up(n, d))
#define DIV_ROUND_UP_ULL(n, d) os_div_round_up(n, d)
#define DIV_ROUND_DOWN_ULL(n, d) ((u64)(n) / (d))
#endif
