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
