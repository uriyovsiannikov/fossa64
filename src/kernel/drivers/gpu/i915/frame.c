// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/i915.h"
#include "kernel/timer.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"

#define PIPE_A_FRAME 0x70040U
#define SAMPLE_NS 90000000ULL
#define PERIODS 3U

/* Measure whole frames. A missed edge, timer stall or variable cadence
 * invalidates the sample. Unsigned subtraction handles counter rollover. */
static uint32_t
measure(const volatile uint32_t *counter)
{
	uint64_t start = timer_monotonic_ns(), first = 0, last = 0;
	uint64_t shortest = UINT64_MAX, longest = 0;
	uint32_t previous = *counter;
	unsigned edges = 0;
	for (unsigned polls = 0; polls < 500000; polls++) {
		uint64_t now = timer_monotonic_ns();
		if (now - start >= SAMPLE_NS)
			break;
		uint32_t current = *counter;
		if (current == previous) {
			__asm__ volatile ("pause");
			continue;
		}
		if (current - previous != 1)
			return 0;
		previous = current;
		if (!edges) {
			first = now;
		} else {
			uint64_t period = now - last;
			if (period < 4000000 || period > 21000000)
				return 0;
			if (period < shortest)
				shortest = period;
			if (period > longest)
				longest = period;
		}
		last = now;
		if (++edges == PERIODS + 1) {
			if (longest - shortest > shortest / 50)
				return 0;
			uint64_t elapsed = last - first;
			return (PERIODS * 1000000000000ULL + elapsed / 2) / elapsed;
		}
	}
	return 0;
}

const char *
i915_frame_sample(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, struct i915_snapshot *s)
{
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	if (s->link.psr || s->link.psr2 || s->link.vrr)
		return "fixed cadence unavailable during PSR or VRR";
	const char *error = i915_check_pipe_a(claim, bar, &s->link);
	if (error)
		return error;
	if (!timer_tsc_frequency())
		return "no calibrated TSC";
	if (!pci_mmio_map_readonly(claim, bar, PIPE_A_FRAME, 4, &map))
		return "frame counter mapping failed";
	uint32_t rate = pci_mmio_lease_address(&map, &ptr) ? measure(ptr) : 0;
	if (!pci_mmio_release(&map))
		return "frame counter unmap failed";
	if (!rate)
		return "frame counter stalled or cadence unstable";
	error = i915_check_pipe_a(claim, bar, &s->link);
	if (error)
		return error;
	s->measured_millihz = rate;
	if (!s->link.edid_index)
		return "no matching EDID timing";
	const struct i915_mode *mode = &s->panel.modes[s->link.edid_index - 1];
	uint32_t delta = rate > mode->millihz ? rate - mode->millihz : mode->millihz - rate;
	if (delta > mode->millihz / 50)
		return "frame counter disagrees with EDID timing";
	uint32_t nominal = s->link.millihz;
	if (nominal && (nominal > rate ? nominal - rate : rate - nominal) > rate / 50)
		return "frame counter disagrees with link clock";
	s->refresh_millihz = mode->millihz;
	return "verified against EDID timing";
}

/* The integrated display cannot hot-unplug. Install once before userspace
 * starts and keep the read-only mapping and PCI claim for the boot. */
#define TRANS_A_CONF 0x70008U
#define TRANS_A_MASK ((3U << 30) | (7U << 21))
#define TRANS_A_ACTIVE (3U << 30)
#define PIPE_WINDOW (I915_PLANE_A_BASE + I915_PLANE_LENGTH - TRANS_A_CONF)

static const volatile uint32_t *pipe_a;

static bool
read_sequence(const volatile uint32_t *regs, uint32_t *sequence)
{
	if ((regs[0] & TRANS_A_MASK) != TRANS_A_ACTIVE)
		return false;
	uint32_t count = regs[(PIPE_A_FRAME - TRANS_A_CONF) / 4];
	if (!i915_plane_a_active(regs + (I915_PLANE_A_BASE - TRANS_A_CONF) / 4,
	    i915_boot_snapshot()->surface))
		return false;
	*sequence = count;
	return true;
}

bool
i915_frame_attach(const struct pci_device_info *device)
{
	static struct pci_device_lease claim;
	static struct pci_mmio_lease map;
	struct pci_bar_resource bar;
	volatile void *ptr;

	if (pipe_a || !i915_boot_snapshot()->refresh_millihz ||
	    !i915_matches(device) || !pci_device_claim(device, &claim))
		return false;
	if (pci_arl_p_display_bar(&claim, &bar) &&
	    pci_mmio_map_readonly(&claim, &bar, TRANS_A_CONF, PIPE_WINDOW, &map)) {
		uint32_t sequence;
		if (pci_mmio_lease_address(&map, &ptr) && read_sequence(ptr, &sequence)) {
			pipe_a = ptr;
			return true;
		}
		pci_mmio_release(&map);
	}
	pci_device_release(&claim);
	return false;
}

bool
i915_frame_counter(uint32_t *sequence)
{
	return pipe_a && sequence && read_sequence(pipe_a, sequence);
}
