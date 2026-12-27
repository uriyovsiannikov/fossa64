// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_LKPI_BITFIELD_H
#define OS_LKPI_BITFIELD_H
#include <linux/bits.h>
#define __bf_shf(mask) (__builtin_ffsll(mask) - 1)
#define FIELD_GET(mask, reg) (((reg) & (mask)) >> __bf_shf(mask))
#endif
