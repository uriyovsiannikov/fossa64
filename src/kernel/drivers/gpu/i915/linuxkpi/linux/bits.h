// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_LKPI_BITS_H
#define OS_LKPI_BITS_H
#include <linux/types.h>
#define BIT(n) (1UL << (n))
#define BIT_ULL(n) (1ULL << (n))
#define GENMASK(h, l) ((~0UL << (l)) & (~0UL >> (sizeof(long) * 8 - 1 - (h))))
#define GENMASK_ULL(h, l) ((~0ULL << (l)) & (~0ULL >> (63 - (h))))
#define __is_constexpr(x) __builtin_constant_p(x)
#define BUILD_BUG_ON_ZERO(x) ((int)sizeof(struct { _Static_assert(!(x), #x); }))
#endif
