// SPDX-License-Identifier: BSD-2-Clause
/* Fixed-mode plane 1A. Use the drm-kmod register definitions. Only
 * PLANE_SURF is writable here, and only driver-owned addresses are used. */
#include "scanout.h"
#include "display.h"
#include "display/skl_universal_plane_regs.h"
#include "kernel/timer.h"

#define REG(offset) (((offset) - 0x70008U) / 4)
#define FRAME REG(0x70040U)
#define CTL REG(_PLANE_CTL_1_A)
#define SURF REG(_PLANE_SURF_1_A)
#define LIVE REG(_PLANE_SURFLIVE_1_A)

static bool
active(const struct i915_flip *f)
{
	return (f->pipe[0] & ((3U << 30) | (7U << 21))) == (3U << 30) &&
	    f->pipe[CTL] == f->control &&
	    f->pipe[REG(_PLANE_STRIDE_1_A)] == f->stride &&
	    f->pipe[REG(_PLANE_SIZE_1_A)] == f->size &&
	    f->pipe[REG(_PLANE_COLOR_CTL_1_A)] == f->color &&
	    !f->pipe[REG(_PLANE_POS_1_A)] && !f->pipe[REG(_PLANE_OFFSET_1_A)];
}

static bool
matches(const struct i915_flip *f, uint32_t expected)
{
	struct i915_plane p;
	return active(f) && i915_read_plane_a(f->pipe + CTL, &p) &&
	    p.flip_compatible && p.width == f->width && p.height == f->buffers[0].height &&
	    p.pitch == f->buffers[0].pitch && p.surface == expected;
}

bool
i915_flip_at_boot(const struct i915_flip *f)
{
	return f->pipe && !f->armed && matches(f, f->boot);
}

static bool
intact(const struct i915_flip *f, unsigned i)
{
	const struct i915_binding *w = &f->windows[i];
	const struct i915_buffer *b = &f->buffers[i];
	if (!b->bound || !b->pinned || w->installed != b->pinned ||
	    !w->entries || w->count != b->pinned + 2 ||
	    w->entries[0] || w->entries[w->count - 1])
		return false;
	for (size_t j = 0; j < b->pinned; j++) {
		uint64_t pte;
		if (!i915_buffer_pte(b, j, &pte) || w->entries[j + 1] != pte)
			return false;
	}
	return true;
}

static void
publish_surfaces(struct i915_flip *f, uint32_t current, uint32_t target)
{
	__atomic_store_n(&f->irq_surfaces, ((uint64_t)target << 32) | current, __ATOMIC_RELEASE);
}

bool
i915_flip_prepare(struct i915_flip *f)
{
	if (!f->pipe || f->armed || f->failed || !timer_tsc_frequency())
		return false;
	f->control = f->pipe[CTL];
	f->stride = f->pipe[REG(_PLANE_STRIDE_1_A)];
	f->size = f->pipe[REG(_PLANE_SIZE_1_A)];
	f->color = f->pipe[REG(_PLANE_COLOR_CTL_1_A)];
	for (unsigned i = 0; i < 2; i++) {
		const struct i915_buffer *b = &f->buffers[i];
		if (!intact(f, i) || b->pitch != f->buffers[0].pitch ||
		    b->height != f->buffers[0].height || (f->surface[i] & 4095) ||
		    f->surface[i] < (256U << 20) ||
		    f->surface[i] + b->pinned * SHM_PAGE_SIZE > (2ULL << 30))
			return false;
	}
	uint64_t span = f->buffers[0].pinned * SHM_PAGE_SIZE;
	if (f->surface[0] + span > f->surface[1] ||
	    (f->boot + span > f->surface[0] && f->boot < f->surface[1] + span))
		return false;
	f->front = 2;
	publish_surfaces(f, f->boot, f->boot);
	return matches(f, f->boot);
}

/* The BSP can take vblank while arm() is waiting for SURFLIVE, or
 * immediately after the latch but before front changes. Accept only the
 * transition we published. This does not confirm the flip to userspace. */
bool
i915_flip_irq_sequence(const struct i915_flip *f, uint32_t *sequence)
{
	if (!f->pipe || !active(f))
		return false;
	uint64_t pair = __atomic_load_n(&f->irq_surfaces, __ATOMIC_ACQUIRE);
	uint32_t current = pair, pending = pair >> 32;
	uint32_t programmed = f->pipe[SURF], live = f->pipe[LIVE];
	if (!((programmed == current && live == current) ||
	    (programmed == pending && (live == current || live == pending))))
		return false;
	*sequence = f->pipe[FRAME];
	return true;
}

/* Posting read plus a bounded wait. A frame edge alone does not prove
 * that this particular surface latched. Counter equality handles wrap. */
static bool
arm(struct i915_flip *f, uint32_t address)
{
	uint64_t start = timer_monotonic_ns();
	uint32_t before = f->pipe[FRAME];
	uint32_t current = f->front < 2 ? f->surface[f->front] : f->boot;
	publish_surfaces(f, current, address);
	f->pipe[SURF] = address;
	for (unsigned i = 0; i < 500000; i++) {
		if (f->pipe[SURF] != address || !active(f))
			return false;
		uint32_t sequence = f->pipe[FRAME];
		if (sequence != before && f->pipe[LIVE] == address) {
			uint64_t timestamp = timer_monotonic_ns();
			if (f->pipe[FRAME] != sequence)
				continue;
			if (!matches(f, address))
				return false;
			publish_surfaces(f, address, address);
			f->sequence = sequence;
			f->arm_ns = start;
			f->timestamp_ns = timestamp;
			return true;
		}
		if (timer_monotonic_ns() - start >= 50000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	return false;
}

static bool
owned(const struct i915_flip *f, uint32_t address)
{
	return address == f->boot || address == f->surface[0] || address == f->surface[1];
}

bool
i915_flip_restore(struct i915_flip *f)
{
	if (!f->armed)
		return true;
	/* A timed-out flip may still be pending. Override it only if both
	 * addresses belong to us and the pipe configuration is unchanged. */
	if (!active(f) || !owned(f, f->pipe[SURF]) || !owned(f, f->pipe[LIVE]) ||
	    !arm(f, f->boot)) {
		f->failed = true;
		return false;
	}
	f->front = 2;
	f->armed = false;
	f->initialized = 0;
	return true;
}

bool
i915_flip_show(struct i915_flip *f, uint64_t stream,
	const struct shm_object *source, const struct os_framebuffer_present *update)
{
	if (!f->pipe || f->failed || !stream || !update)
		return false;
	uint32_t current = f->front == 2 ? f->boot : f->surface[f->front];
	unsigned next = f->front == 0 ? 1 : 0;
	if (!matches(f, current))
		goto fail;
	if (f->stream != stream || f->previous.pitch != update->pitch)
		f->initialized = 0;
	const struct os_framebuffer_present *history = f->initialized == 2 ? &f->previous : NULL;
	if (f->copy) {
		if (!f->finish || !intact(f, next) || !f->copy(next, source, update, history))
			goto fail;
		/* The engine writes pixels, never GGTT. Check the target mapping
		 * while BCS runs, then drain even if the mapping changed. */
		bool valid = intact(f, next);
		if (!f->finish() || !valid)
			goto fail;
	} else {
		if (!i915_buffer_upload(&f->buffers[next], f->width, source, update, history))
			return false;
		if (!intact(f, next))
			goto fail;
	}
	if (!matches(f, current))
		goto fail;
	f->stream = stream;
	f->armed = true;
	if (!arm(f, f->surface[next]))
		goto fail;
	f->previous = *update;
	f->front = next;
	if (f->initialized < 2)
		f->initialized++;
	return true;
fail:
	f->failed = true;
	(void)i915_flip_restore(f);
	return false;
}
