// SPDX-License-Identifier: BSD-2-Clause
/* Static linking only. Keep the upstream declarations checked without
 * extending the OpenSillicon loadable module ABI. */
#define EXPORT_SYMBOL(name) _Static_assert(sizeof(&name) != 0, #name)
