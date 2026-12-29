// SPDX-License-Identifier: BSD-2-Clause
/* Pipe A, linear 64x64 ARGB. Register layout: Intel i915 intel_cursor_regs.h.
 * Keep firmware's DDB and watermarks. Never take over an enabled plane. */
#include "abi/drm.h"
#include "kernel/i915.h"
#include "kernel/errno.h"
#include "kernel/timer.h"
#include "kernel/vmm.h"
#include "scanout.h"
#include <string.h>

#define REG(a) (((a) - 0x70008U) / 4)
#define CTL REG(0x70080)
#define BASE REG(0x70084)
#define POS REG(0x70088)
#define LIVE REG(0x700ac)
#define WM REG(0x70140)
#define BUF REG(0x7017c)
#define FRAME REG(0x70040)
#define ARGB64 0x27U

static struct {
	struct i915_flip *flip;
	struct i915_flip_stats *stats;
	struct i915_buffer image[2];
	struct i915_binding window[2];
	uint32_t address[2], saved_pos;
	unsigned front;
	bool ready, visible;
} cur;

void
i915_cursor_init(struct i915_flip *f, struct i915_flip_stats *stats, uint32_t guard,
    volatile uint64_t *entries, const uint64_t *original)
{
	if (cur.ready || cur.image[0].object)
		return;
	volatile uint32_t *r = f->pipe;
	stats->cursor_buf = r[BUF];
	stats->cursor_wm = r[WM];
	unsigned first = r[BUF] & 8191, last = (r[BUF] >> 16) & 8191;
	unsigned blocks = r[WM] & 8191;
	if (r[CTL] || r[BASE] || r[LIVE]) {
		stats->cursor_status = "firmware busy";
		return;
	}
	if (!(r[WM] & (1U << 31)) || !blocks || last <= first || blocks > last - first ||
	    (r[BUF] & ~0x1fff1fffU)) {
		stats->cursor_status = "no cursor watermark or DDB";
		return;
	}
	if (!entries || !original || !guard) {
		stats->cursor_status = "no guarded GGTT space";
		return;
	}
	cur.flip = f;
	cur.stats = stats;
	cur.saved_pos = r[POS];
	for (unsigned i = 0; i < 2; i++) {
		cur.window[i] = (struct i915_binding){ .entries = entries + 6*i,
		    .original = original + 6*i, .count = 6 };
		cur.address[i] = (guard + 6*i + 1) * 4096U;
	}
	stats->cursor_status = "ready";
	cur.ready = true;
}

static bool
prepare(void)
{
	for (unsigned i = 0; i < 2; i++)
		if (!i915_buffer_create(&cur.image[i], 256, 64))
			goto fail;
	if (i915_bind_pair(cur.image, cur.window))
		return true;
fail:
	for (unsigned i = 0; i < 2; i++)
		(void)i915_buffer_release(&cur.image[i]);
	cur.ready = false;
	cur.stats->cursor_status = "cursor binding failed";
	return false;
}

static bool
intact(unsigned i)
{
	struct i915_binding *w = &cur.window[i];
	if (w->installed != 4 || w->entries[0] || w->entries[5])
		return false;
	for (unsigned j = 0; j < 4; j++) {
		uint64_t pte;
		if (!i915_buffer_pte(&cur.image[i], j, &pte) || w->entries[j+1] != pte)
			return false;
	}
	return true;
}

/* Image changes wait for the live base before reusing the other image.
 * Pure motion arms the same base and needs no busy wait. */
static bool
latched(uint32_t address)
{
	volatile uint32_t *r = cur.flip->pipe;
	uint32_t before = r[FRAME];
	uint64_t start = timer_monotonic_ns();
	for (unsigned i = 0; i < 500000; i++) {
		if (r[FRAME] != before && r[LIVE] == address && r[BASE] == address)
			return true;
		if (timer_monotonic_ns() - start >= 50000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	return false;
}

void
i915_cursor_hide(void)
{
	if (!cur.visible)
		return;
	volatile uint32_t *r = cur.flip->pipe;
	if (r[CTL] == ARGB64 && r[BASE] == cur.address[cur.front]) {
		r[CTL] = 0;
		r[POS] = cur.saved_pos;
		r[BASE] = 0;
		if (!r[CTL] && latched(0)) {
			cur.visible = false;
			cur.stats->cursor_status = "hidden";
			return;
		}
	}
	cur.ready = false;
	cur.stats->cursor_status = "hide unconfirmed";
}

static uint32_t
position(int32_t value)
{
	return value < 0 ? 0x8000U | (uint32_t)-value : (uint32_t)value;
}

int
i915_cursor_update(const struct shm_object *source, const struct os_drm_cursor *cmd,
    const uint32_t *pixels)
{
	if (!cur.ready || !cur.flip->armed || cur.flip->failed ||
	    !source || cur.flip->stream != (uintptr_t)source)
		return -EOPNOTSUPP;
	if (cmd->op == OS_CURSOR_HIDE) {
		i915_cursor_hide();
		return cur.visible ? -EIO : 0;
	}
	if (cmd->x < -63 || cmd->y < -63 || cmd->x >= (int32_t)cur.flip->width ||
	    cmd->y >= (int32_t)cur.flip->buffers[0].height ||
	    (cmd->op != OS_CURSOR_SET && cmd->op != OS_CURSOR_MOVE) ||
	    (cmd->op == OS_CURSOR_SET) != !!pixels || (!pixels && !cur.visible))
		return -EINVAL;
	volatile uint32_t *r = cur.flip->pipe;
	uint32_t base = cur.visible ? cur.address[cur.front] : 0;
	uint32_t seq;
	if (!i915_flip_irq_sequence(cur.flip, &seq) || r[BUF] != cur.stats->cursor_buf ||
	    r[WM] != cur.stats->cursor_wm || r[CTL] != (cur.visible ? ARGB64 : 0) ||
	    r[BASE] != base || r[LIVE] != base)
		goto fail;
	if (!cur.image[0].object && !prepare())
		return -EIO;
	unsigned next = pixels && cur.visible ? cur.front ^ 1U : cur.front;
	if (!intact(next))
		goto fail;
	if (pixels) {
		struct i915_buffer *image = &cur.image[next];
		for (unsigned j = 0; j < 4; j++)
			memcpy((void *)(vmm_hhdm_offset() + image->object->pages[j]),
			    pixels + 1024*j, 4096);
		/* The binding stays installed, but this image is not live. */
		for (unsigned j = 0; j < 4; j++)
			for (unsigned k = 0; k < 4096; k += 64)
				__asm__ volatile ("clflush (%0)" :: "r"(vmm_hhdm_offset() +
				    image->object->pages[j] + k) : "memory");
		__asm__ volatile ("mfence" ::: "memory");
		if (!cur.visible)
			r[CTL] = ARGB64;
	}
	r[POS] = position(cmd->x) | (position(cmd->y) << 16);
	r[BASE] = cur.address[next];
	cur.front = next;
	cur.visible = true;
	if (r[BASE] != cur.address[next] || r[CTL] != ARGB64 ||
	    (pixels && !latched(cur.address[next])))
		goto fail;
	cur.stats->cursor_images += !!pixels;
	cur.stats->cursor_moves++;
	cur.stats->cursor_status = "active";
	return 0;
fail:
	i915_cursor_hide();
	cur.ready = false;
	cur.stats->cursor_status = "plane check failed";
	return -EIO;
}
