// SPDX-License-Identifier: BSD-2-Clause
#ifndef OS_LKPI_BUILD_BUG_H
#define OS_LKPI_BUILD_BUG_H
#ifndef static_assert
#define static_assert(expr, ...) _Static_assert((expr), #expr)
#endif
#endif
