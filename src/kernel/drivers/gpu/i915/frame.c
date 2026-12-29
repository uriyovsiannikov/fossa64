// SPDX-License-Identifier: BSD-2-Clause
#include "abi/drm.h"
#include "kernel/i915.h"
#include "kernel/timer.h"
#include "kernel/errno.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"
#include "scanout.h"
#include "blt.h"
#include "guc.h"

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
static struct i915_flip flips;
static struct i915_flip_stats stats;

/* Snapshot on the same BSP path as presentation. No register reads,
 * physical addresses, client cookies or per-client pointers. */
bool
i915_flip_stats(struct i915_flip_stats *out)
{
	if (!flips.pipe)
		return false;
	*out = stats;
	out->active = flips.armed;
	out->disabled = flips.failed;
	out->bcs = flips.copy != NULL;
	return true;
}

static bool
read_sequence(const volatile uint32_t *regs, uint32_t *sequence)
{
	if ((regs[0] & TRANS_A_MASK) != TRANS_A_ACTIVE)
		return false;
	uint32_t count = regs[(PIPE_A_FRAME - TRANS_A_CONF) / 4];
	if (!i915_plane_a_active(regs + (I915_PLANE_A_BASE - TRANS_A_CONF) / 4,
	    flips.armed && flips.front < 2 ? flips.surface[flips.front] :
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

static struct pci_device_lease owner;
static struct pci_bar_resource display_bar;

bool
i915_vblank_sequence(uint32_t *sequence)
{
	return i915_flip_irq_sequence(&flips, sequence);
}

bool
i915_vblank_attach(void)
{
	return flips.pipe && !flips.failed && i915_irq_start(&owner, &display_bar);
}

/* Keep the boot staging path available for incompatible sources. A
 * direct stream owns a separate immutable PPGTT until GuC retires it. */
static struct i915_buffer staging, tables, imported, direct_tables;
static bool direct;

static bool
close_stream(void)
{
	const char *error = i915_bcs_end_frames(&stats);
	if (error) {
		stats.copy_error = error;
		return false;
	}
	if (direct) {
		direct = false;
		if (!i915_buffer_release(&direct_tables) || !i915_buffer_release(&imported)) {
			stats.copy_error = "source release failed";
			return false;
		}
	}
	return true;
}
/* Borrowed only for the synchronous BSP presentation below. */
static const struct os_drm_compose *composition;
static uint64_t stage_start, submit_start, issued, wait_start, submit_end;

static bool
copy_frame(unsigned target, const struct shm_object *source,
    const struct os_framebuffer_present *update, const struct os_framebuffer_present *history)
{
	stage_start = timer_monotonic_ns();
	static struct i915_blt_batch batch;
	const struct i915_snapshot *s = i915_boot_snapshot();
	/* Switching objects mid-session falls back to staging until leave.
	 * flip_show resets the damage history on an object or pitch change. */
	if (direct && (source != imported.object || update->pitch != imported.pitch) &&
	    !close_stream())
		return false;
	if (!flips.armed && update->pitch == staging.pitch &&
	    i915_source_pin(&imported, source, staging.pitch, staging.height)) {
		direct = i915_present_map(&direct_tables, &imported, flips.buffers);
		if (!direct)
			(void)i915_buffer_release(&imported);
	}
	struct i915_buffer *input = direct ? &imported : &staging;
	struct i915_buffer *pool = direct ? &direct_tables : &tables;
	struct i915_blt_surface src = {I915_BLT_SRC, staging.pinned,
	    staging.pitch, s->width, s->height};
	struct i915_blt_surface dst = src;
	dst.address = target ? I915_BLT_DST2 : I915_BLT_DST;
	stats.guc = (struct i915_frame_probe){0};
	if (!i915_blt_begin(&batch, &s->gt, src, dst) ||
	    !(composition ?
	    i915_stage_partition(&batch, input, source, update, history, composition, &stats) :
	    i915_stage_frame(&batch, input, source, update, history, !flips.initialized, &stats)) ||
	    !i915_blt_end(&batch) ||
	    !i915_present_batch(pool, &batch))
		stats.copy_error = "staging or batch build failed";
	else {
		submit_start = timer_monotonic_ns();
		stats.copy_error = i915_bcs_submit_frame(pool->object->pages[0], &stats);
		issued = timer_monotonic_ns();
	}
	return !stats.copy_error;
}

static bool
finish_frame(void)
{
	wait_start = timer_monotonic_ns();
	stats.copy_error = i915_bcs_finish_frame(&stats);
	submit_end = timer_monotonic_ns();
	if (stats.copy_error)
		return false;
	/* Completion and the subsequent display latch are independent. */
	stats.bcs_completed++;
	return true;
}

bool
i915_bcs_present_active(void)
{
	return flips.pipe && flips.copy && !flips.failed;
}

/* Acquired once, before the read-only counter attaches. Keep the claim,
 * both guarded GSM leases and every pinned page until shutdown. */
bool
i915_flip_attach(const struct pci_device_info *device, const struct boot_info *boot)
{
	static struct pci_mmio_lease mappings[3];
	const struct i915_snapshot *s = i915_boot_snapshot();
	const uint32_t *start = s->memory.candidate;
	size_t count = (size_t)s->verified_pages + 2;
	struct pci_bar_resource bar;
	volatile void *ptr;
	volatile uint64_t *cursor_entries = NULL;
	uint32_t guard_page = s->memory.cursor_guard;
	unsigned mapped = 0;
	bool bcs = s->guc.retained;
	if (pipe_a || flips.buffers[0].object || flips.buffers[1].object ||
	    !s->memory.flip_gsm || !s->refresh_millihz || s->link.psr || s->link.psr2 ||
	    s->link.vrr || s->width != 3120 || s->height != 2080 ||
	    !s->verified_pages || count > 8194 || !start[0] || start[0] + count > start[1] ||
	    !i915_matches(device) || (bcs ? !i915_bcs_claim(&owner, &bar) : !pci_device_claim(device, &owner)))
		return false;
	flips = (struct i915_flip){ .boot = s->surface, .width = s->width };
	if ((!bcs && !pci_arl_p_display_bar(&owner, &bar)) ||
	    i915_check_pipe_a(&owner, &bar, &s->link))
		goto fail;
	for (unsigned i = 0; i < 2; i++) {
		/* Align the lease, but leave all PTEs preceding the guard untouched. */
		uint32_t guard = start[i] - 1, prefix = guard % 512;
		size_t length = count + prefix;
		bool tail = bcs && s->memory.uninitialized_windows && guard_page >= guard + count &&
		    guard_page + I915_CURSOR_ENTRIES <= ((guard + count + 511U) & ~511U);
		if (tail)
			length = guard_page + I915_CURSOR_ENTRIES - (guard - prefix);
		if ((i && guard - prefix < start[0] - 1 + count) ||
		    !pci_arl_p_gsm_window(&owner, &bar, boot, s->memory.flip_gsm,
		    guard - prefix, length, &mappings[i]))
			goto fail;
		mapped++;
		if (!pci_mmio_lease_address(&mappings[i], &ptr))
			goto fail;
		flips.windows[i] = (struct i915_binding){ .entries = (volatile uint64_t *)ptr + prefix,
		    .count = count };
		if (tail)
			cursor_entries = flips.windows[i].entries + (guard_page - guard);
		if (s->memory.uninitialized_windows) {
			if (!bcs)
				goto fail;
			flips.windows[i].original = i915_window_snapshot(start[i] - 1, count);
			if (!flips.windows[i].original)
				goto fail;
		}
		flips.surface[i] = start[i] * SHM_PAGE_SIZE;
		if (!i915_buffer_create(&flips.buffers[i], s->pitch, s->height))
			goto fail;
	}
	if (bcs) {
		if (!i915_buffer_flush(&flips.buffers[0]) || !i915_buffer_flush(&flips.buffers[1]) ||
		    !i915_buffer_create(&staging, s->pitch, s->height) ||
		    !i915_present_map(&tables, &staging, flips.buffers))
			goto fail;
		flips.copy = copy_frame;
		flips.finish = finish_frame;
	}
	if (!pci_mmio_map(&owner, &bar, TRANS_A_CONF, PIPE_WINDOW, &mappings[2]))
		goto fail;
	mapped++;
	uint32_t sequence;
	if (!pci_mmio_lease_address(&mappings[2], &ptr) || !read_sequence(ptr, &sequence))
		goto fail;
	flips.pipe = ptr;
	if (!i915_bind_pair(flips.buffers, flips.windows) || !i915_flip_prepare(&flips))
		goto fail;
	if (bcs)
		i915_cursor_init(&flips, &stats, guard_page, cursor_entries,
		    i915_window_snapshot(guard_page, I915_CURSOR_ENTRIES));
	display_bar = bar;
	pipe_a = flips.pipe;
	return true;
fail:
	flips.pipe = NULL;
	if (bcs) {
		(void)i915_buffer_release(&tables);
		(void)i915_buffer_release(&staging);
	}
	/* Nothing has been armed. Do not free pages on an uncertain rollback. */
	if (!i915_unbind_pair(flips.buffers, flips.windows))
		return false;
	for (unsigned i = 0; i < 2; i++)
		(void)i915_buffer_release(&flips.buffers[i]);
	while (mapped)
		(void)pci_mmio_release(&mappings[--mapped]);
	if (!bcs)
		(void)pci_device_release(&owner);
	return false;
}

/* These calls run on the console's BSP syscall path. No page is
 * released or rebound while the hardware might still reference it. */
int
i915_compose(const struct shm_object *source, const struct os_framebuffer_present *update,
    const struct os_drm_compose *plan)
{
	if (!i915_bcs_present_active())
		return -EOPNOTSUPP;
	if (plan && !plan->count && !plan->fills && !plan->moves)
		return i915_flip_present(source, update);
	if (!i915_partition_valid(plan, flips.width, flips.buffers[0].height))
		return -EINVAL;
	composition = plan;
	int result = i915_flip_present(source, update);
	composition = NULL;
	return result;
}

int
i915_flip_present(const struct shm_object *source, const struct os_framebuffer_present *update)
{
	if (!flips.pipe)
		return -ENODEV;
	if (flips.failed)
		return i915_flip_at_boot(&flips) ? -ENODEV : -EIO;
	if (!source || !framebuffer_damage_valid(flips.width, flips.buffers[0].height, update))
		return -EINVAL;
	bool first = !flips.armed;
	uint64_t last = flips.timestamp_ns;
	uint64_t enter = flips.copy ? timer_monotonic_ns() : 0;
	if (i915_flip_show(&flips, (uintptr_t)source, source, update)) {
		if (!first) {
			/* Frame counter wraps modulo 2^32. Long gaps may be idle. */
			uint32_t gap = flips.sequence - stats.last_sequence;
			/* Exclude session starts and long pauses. Account for
			 * both GGTT checks separately from the copy engine. */
			if (flips.copy && gap && gap <= 3 && last <= enter &&
			    enter <= stage_start && stage_start <= submit_start &&
			    submit_start <= issued && issued <= wait_start &&
			    wait_start <= submit_end && submit_end <= flips.arm_ns &&
			    flips.arm_ns <= flips.timestamp_ns) {
				stats.sampled++;
				stats.outside_ns += enter - last;
				stats.guard_ns += (stage_start - enter) + (flips.arm_ns - submit_end);
				stats.stage_ns += submit_start - stage_start;
				stats.submit_ns += issued - submit_start;
				stats.overlap_ns += wait_start - issued;
				stats.wait_ns += submit_end - wait_start;
				stats.latch_ns += flips.timestamp_ns - flips.arm_ns;
			}
			if (gap == 1)
				stats.one_period++;
			else if (gap == 2)
				stats.two_periods++;
			else
				stats.other_gaps++;
		}
		stats.presented++;
		stats.last_sequence = flips.sequence;
		if (first)
			klog("i915: pipe A flip confirmed by live surface and frame counter\n");
		return 0;
	}
	if (!flips.failed)
		return -EINVAL;
	stats.failures++;
	i915_cursor_hide();
	if (flips.copy) {
		const char *error = i915_bcs_end_frames(&stats);
		if (error)
			stats.copy_error = error;
	}
	if (stats.copy_error) {
		klog("i915: BCS0 stopped after frames=");
		klog_u64(stats.presented);
		klog(" reason=");
		klog(stats.copy_error);
		klog("\n");
	} else
		klog("i915: flips disabled after surface or timing mismatch\n");
	/* The firmware buffer missed earlier damage. Request a full repaint
	 * only when its address is confirmed live again. */
	if (!i915_flip_at_boot(&flips)) {
		klog("i915: firmware surface unconfirmed, repaint blocked\n");
		return -EIO;
	}
	klog("i915: firmware surface confirmed, requesting full CPU repaint\n");
	return -EAGAIN;
}

/* PAGE_FLIP has no damage list. The event describes the latch observed
 * by arm(), even if another frame starts before userspace reads it. */
int
i915_page_flip(const struct shm_object *source, uint32_t pitch, uint32_t *sequence,
    uint64_t *timestamp_ns)
{
	if (!flips.pipe || flips.failed)
		return -EOPNOTSUPP;
	struct os_framebuffer_present full = {
		.pitch = pitch, .count = 1,
		.damage = {{0, 0, flips.width, flips.buffers[0].height}}
	};
	int error = i915_flip_present(source, &full);
	if (error)
		return error;
	stats.page_flips++;
	*sequence = flips.sequence;
	*timestamp_ns = flips.timestamp_ns;
	return 0;
}

bool
i915_flip_leave(const struct shm_object *source)
{
	if (!flips.armed || (source && flips.stream != (uintptr_t)source))
		return true;
	i915_cursor_hide();
	/* A poisoned channel can report inactive without retirement.
	 * Quarantine both source and tables on any uncertain completion. */
	if (flips.copy && !flips.failed && !close_stream()) {
		stats.failures++;
		flips.failed = true;
	}
	if (i915_flip_restore(&flips))
		return true;
	stats.failures++;
	klog("i915: firmware surface restore unconfirmed, buffers remain pinned\n");
	return false;
}
