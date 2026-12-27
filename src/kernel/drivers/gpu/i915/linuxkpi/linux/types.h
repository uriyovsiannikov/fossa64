// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_LKPI_TYPES_H
#define OS_LKPI_TYPES_H
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define U8_MAX UINT8_MAX
#define U32_MAX UINT32_MAX
#define U64_MAX UINT64_MAX
#define __packed __attribute__((__packed__))
#ifdef __STRICT_ANSI__
#define typeof __typeof__
#endif
#endif
