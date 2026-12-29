// SPDX-License-Identifier: BSD-2-Clause
/* Linked only by weston-drm-check. QEMU has a firmware framebuffer and
 * no Arrow Lake display engine. Exercise devfs, GEM and shadow updates
 * without pretending to have verified a hardware route or a frame clock. */
#include "kernel/drm.h"

bool __wrap_drm_card_available(void)
{
	return true;
}

#ifdef TEST_FLIP_EVENTS
#include "kernel/i915.h"
#include "kernel/framebuffer_device.h"
#include "kernel/timer.h"

/* Test only. Supply a synthetic route for the QEMU 1024x768 boot mode.
 * Replace the plane latch with a real copy to the emulated framebuffer.
 * The ioctl, access check, event queue, poll and read are production code. */
const struct i915_snapshot *__wrap_i915_boot_snapshot(void)
{
	static const struct i915_snapshot display = {
		.status = "synthetic Weston event test",
		.width = 1024, .height = 768, .pitch = 4096,
		.refresh_millihz = 60000, .link.edid_index = 1,
		.panel = {.count = 1, .modes = {{
			.h = {1024, 1048, 1184, 1344, false},
			.v = {768, 771, 777, 806, false},
			.clock_khz = 65000, .millihz = 60000
		}}}
	};
	return &display;
}

int __wrap_i915_page_flip(const struct shm_object *src, uint32_t pitch,
    uint32_t *sequence, uint64_t *ns)
{
	static uint32_t counter;
	struct os_framebuffer_present req = {
		.pitch = pitch, .count = 1, .damage = {{0, 0, 1024, 768}}
	};
	int error = framebuffer_device_present_object(&req, src);
	if (!error) {
		*sequence = ++counter;
		*ns = timer_monotonic_ns();
	}
	return error;
}
/* Only this QEMU binary substitutes a BSP timer edge for display MSI. */
static uint32_t test_sequence;
uint64_t __wrap_i915_vblank_count(bool *enabled)
{
	*enabled = true;
	return test_sequence;
}

void __wrap_i915_vblank_watchdog(void)
{
	drm_vblank_signal(true, ++test_sequence, timer_monotonic_ns());
}
#endif

#ifndef TEST_FLIP_EVENTS
#include "abi/drm.h"
#include "kernel/errno.h"
#include "kernel/framebuffer_device.h"
#include "kernel/shm.h"
#include "kernel/vmm.h"
#include "blt.h"

/* Test-only CPU reference for the 1024x768 QEMU output. Keep the
 * compositor's deferred pixels untouched, as the real BCS path does. */
int __wrap_i915_compose(const struct shm_object *src, const struct os_framebuffer_present *update,
    const struct os_drm_compose *plan)
{
	if (update->pitch != SHM_PAGE_SIZE || src->page_count != 768 ||
	    !i915_partition_valid(plan, 1024, 768))
		return -EINVAL;
	struct shm_object *out;
	if (!shm_object_create(768, &out))
		return -ENOMEM;
	uint64_t base = vmm_hhdm_offset();
	for (unsigned i = 0; i < plan->count; i++) {
		const struct drm_clip_rect *r = &plan->boxes[i];
		for (unsigned y = r->y1; y < r->y2; y++) {
			uint32_t *dst = (void *)(base + out->pages[y]);
			const uint32_t *row = (void *)(base + src->pages[y]);
			for (unsigned x = r->x1; x < r->x2; x++)
				dst[x] = i < plan->fills ? plan->color : row[x];
		}
	}
	int rc = framebuffer_device_present_object(update, out);
	shm_object_release(out);
	return rc;
}
#endif
