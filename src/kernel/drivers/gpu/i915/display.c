// SPDX-License-Identifier: MIT
/*
 * Copyright © 2020, 2024 Intel Corporation
 * Linear plane subset of Linux v6.12 i915 skl_get_initial_plane_config()
 * and skl_universal_plane_regs.h. See LICENSE.MIT.
 */
#include "display.h"

/* DWORD indices relative to PLANE_CTL_1_A. */
enum {
	CTL = 0, STRIDE = 0x08 / 4, POS = 0x0c / 4, SIZE = 0x10 / 4,
	SURF = 0x1c / 4, OFFSET = 0x24 / 4,
	SURFLIVE = 0x2c / 4, COLOR_CTL = 0x4c / 4
};
#define ENABLE (1U << 31)
#define FORMAT_MASK (31U << 23)
#define FORMAT_8888 (4U << 24)
#define ORDER_RGBX (1U << 20)
#define DECOMPRESS ((1U << 15) | (1U << 4))
#define TILING (7U << 10)
#define REFLECT_X (1U << 8)
#define ROTATION 3U
#define ALPHA (3U << 4)

bool
i915_plane_a_active(const volatile uint32_t *regs, uint32_t surface)
{
	return (regs[CTL] & ENABLE) && regs[SURF] == surface && regs[SURFLIVE] == surface;
}

bool
i915_read_plane_a(const volatile uint32_t *regs, struct i915_plane *plane)
{
	uint32_t ctl = regs[CTL];
	if (!(ctl & ENABLE) || (ctl & FORMAT_MASK) != FORMAT_8888 ||
	    (ctl & (DECOMPRESS | TILING | REFLECT_X | ROTATION)))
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
		.pitch = (regs[STRIDE] & 0xfffU) * 64U,
		.surface = surface,
		.rgbx = (ctl & ORDER_RGBX) != 0
	};
	/* Reject surface flags (including decryption), cropping and flips. */
	if ((surface & 0xfffU) || regs[OFFSET] || regs[POS] ||
	    (regs[COLOR_CTL] & ALPHA) || result.pitch < result.width * 4U ||
	    regs[SIZE] != size || (regs[STRIDE] & 0xfffU) * 64U != result.pitch ||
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
