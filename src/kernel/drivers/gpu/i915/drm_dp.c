// SPDX-License-Identifier: BSD-2-Clause
#include <drm/display/drm_dp_helper.h>

/* Built into the kernel. Keep the upstream export declarations checked
 * without adding any of these symbols to the loadable module ABI. */
#define EXPORT_SYMBOL(name) _Static_assert(sizeof(&name) != 0, #name)
#include "upstream/drivers/gpu/drm/display/drm_dp_helper.c.inc"
