// SPDX-License-Identifier: BSD-2-Clause
/* Linked only by weston-drm-check. QEMU has a firmware framebuffer and
 * no Arrow Lake display engine. Exercise devfs, GEM and shadow updates
 * without pretending to have verified a hardware route or a frame clock. */
#include "kernel/drm.h"

bool __wrap_drm_card_available(void)
{
	return true;
}
