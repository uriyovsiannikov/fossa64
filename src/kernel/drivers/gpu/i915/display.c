// SPDX-License-Identifier: MIT
/*
 * Copyright © 2020, 2024 Intel Corporation
 * Linear plane subset of Linux v6.12 i915 skl_get_initial_plane_config()
 * and skl_universal_plane_regs.h. See LICENSE.MIT.
 */
#include "display.h"
#include "display/skl_universal_plane_regs.h"

/* DWORD indices relative to PLANE_CTL_1_A. */
#define INDEX(name) ((_PLANE_##name##_1_A - I915_PLANE_A_BASE) / 4)
enum {
	CTL = INDEX(CTL), STRIDE = INDEX(STRIDE), POS = INDEX(POS),
	SIZE = INDEX(SIZE), SURF = INDEX(SURF), OFFSET = INDEX(OFFSET),
	SURFLIVE = INDEX(SURFLIVE), COLOR_CTL = INDEX(COLOR_CTL)
};
#undef INDEX
_Static_assert((COLOR_CTL + 1) * 4 == I915_PLANE_LENGTH, "plane A window");
_Static_assert(_PLANE_CTL_1_A == I915_PLANE_A_BASE, "plane A base");
#define DECOMPRESS (PLANE_CTL_RENDER_DECOMPRESSION_ENABLE | PLANE_CTL_MEDIA_DECOMPRESSION_ENABLE)

bool
i915_plane_a_active(const volatile uint32_t *regs, uint32_t surface)
{
	return (regs[CTL] & PLANE_CTL_ENABLE) && regs[SURF] == surface && regs[SURFLIVE] == surface;
}

bool
i915_read_plane_a(const volatile uint32_t *regs, struct i915_plane *plane)
{
	uint32_t ctl = regs[CTL];
	if (!(ctl & PLANE_CTL_ENABLE) || (ctl & PLANE_CTL_FORMAT_MASK_ICL) != PLANE_CTL_FORMAT_XRGB_8888 ||
	    (ctl & (DECOMPRESS | PLANE_CTL_TILED_MASK | PLANE_CTL_FLIP_HORIZONTAL | PLANE_CTL_ROTATE_MASK)))
		return false;

	uint32_t surface = regs[SURF];
	/* SURF may already describe a queued flip. Require the active
	 * surface to agree on both sides of the geometry reads. */
	if (regs[SURFLIVE] != surface)
		return false;
	uint32_t size = regs[SIZE];
	struct i915_plane result = {
		.width = (size & 0xffffU) + 1,
		.height = (size >> 16) + 1,
		.pitch = (regs[STRIDE] & PLANE_STRIDE__MASK) * 64U,
		.surface = surface,
		.rgbx = (ctl & PLANE_CTL_ORDER_RGBX) != 0,
		.flip_compatible = !(ctl & (PLANE_CTL_ORDER_RGBX | PLANE_CTL_ASYNC_FLIP |
		    PLANE_CTL_KEY_ENABLE_MASK))
	};
	/* Reject surface flags (including decryption), cropping and flips. */
	if ((surface & 0xfffU) || regs[OFFSET] || regs[POS] ||
	    (regs[COLOR_CTL] & PLANE_COLOR_ALPHA_MASK) || result.pitch < result.width * 4U ||
	    regs[SIZE] != size || (regs[STRIDE] & PLANE_STRIDE__MASK) * 64U != result.pitch ||
	    regs[SURFLIVE] != surface || regs[SURF] != surface || regs[CTL] != ctl)
		return false;
	*plane = result;
	return true;
}

bool
i915_layout_matches(const struct i915_plane *plane,
	const struct os_framebuffer_info *fb)
{
	uint64_t bytes = (uint64_t)plane->pitch * plane->height;
	return bytes <= fb->size &&
	    fb->width == plane->width && fb->height == plane->height &&
	    fb->pitch == plane->pitch && fb->bits_per_pixel == 32 &&
	    fb->red_mask_size == 8 && fb->green_mask_size == 8 &&
	    fb->blue_mask_size == 8 && fb->green_mask_shift == 8 &&
	    fb->red_mask_shift == (plane->rgbx ? 0 : 16) &&
	    fb->blue_mask_shift == (plane->rgbx ? 16 : 0);
}
