// SPDX-License-Identifier: BSD-2-Clause
/* Private staging buffer for the FreeBSD drm-kmod intel_migrate emitters.
 * There is no hardware tail update or user command parser here. */
#include "blt.h"
#include "kernel/errno.h"
#include <linux/bitfield.h>
#include "upstream/drivers/gpu/drm/i915/gt/intel_gpu_commands.h.inc"

#define PAGE_SHIFT 12
#define PAGE_SIZE (1U << PAGE_SHIFT)
#define S16_MAX INT16_MAX
#define IP_VER(major, minor) (((major) << 8) | (minor))
#define GRAPHICS_VER(i915) ((i915)->ip.major)
#define GRAPHICS_VER_FULL(i915) IP_VER((i915)->ip.major, (i915)->ip.release)
#define GEM_BUG_ON(x) do { if (x) return -EINVAL; } while (0)
#define IS_ERR(ptr) ((ptr) == NULL)
#define PTR_ERR(ptr) (-ENOSPC)
#define FIELD_PREP(mask, value) (((uint32_t)(value) << __bf_shf(mask)) & (mask))

struct drm_i915_private { struct i915_gt_info ip; };
struct intel_gt { struct { unsigned uc_index; } mocs; };
struct intel_engine_cs { struct intel_gt *gt; unsigned instance; };
struct i915_request {
	struct drm_i915_private *i915;
	struct intel_engine_cs *engine;
	struct i915_blt_batch *batch;
};

static u32 *
intel_ring_begin(struct i915_request *rq, unsigned count)
{
	struct i915_blt_batch *b = rq->batch;
	unsigned room = sizeof(b->words) / sizeof(*b->words) - 2;
	if (!b->ready || b->sealed || b->used > room || count > room - b->used)
		return NULL;
	return b->words + b->used;
}

static void
intel_ring_advance(struct i915_request *rq, u32 *end)
{
	rq->batch->used = end - rq->batch->words;
}

#include "upstream/drivers/gpu/drm/i915/gt/intel_migrate.c.inc"

static bool
valid(struct i915_blt_surface s)
{
	uint64_t bytes = (uint64_t)s.pages << PAGE_SHIFT;
	return s.address && !(s.address & (PAGE_SIZE - 1)) &&
	    s.pages && s.pages <= 8192 && s.address + bytes <= (1ULL << 32) &&
	    s.width && s.width <= 8192 && s.height && s.height <= 8192 &&
	    s.pitch >= s.width * 4 && s.pitch <= 32768 && !(s.pitch & 3) &&
	    (uint64_t)s.pitch * s.height <= bytes;
}

bool
i915_blt_begin(struct i915_blt_batch *b, const struct i915_gt_info *gt,
    struct i915_blt_surface src, struct i915_blt_surface dst)
{
	if (!b)
		return false;
	b->ready = false;
	b->sealed = false;
	b->used = 0;
	if (!gt || gt->estimated || gt->major != 12 || gt->release < 70 ||
	    gt->release > 74 || gt->uc_index != 9 || !valid(src) || !valid(dst) ||
	    src.width != dst.width || src.height != dst.height ||
	    ((uint64_t)src.address + src.pages * PAGE_SIZE > dst.address &&
	    (uint64_t)dst.address + dst.pages * PAGE_SIZE > src.address))
		return false;
	b->gt = *gt;
	b->src = src;
	b->dst = dst;
	b->ready = true;
	return true;
}

static bool
emit(struct i915_blt_batch *b, const struct os_framebuffer_damage *r, uint32_t color, bool fill)
{
	if (!b || !b->ready || b->sealed)
		return false;
	struct drm_i915_private dev = { .ip = b->gt };
	struct intel_gt gt = { .mocs.uc_index = b->gt.uc_index };
	struct intel_engine_cs engine = { .gt = &gt, .instance = 0 };
	struct i915_request rq = { .i915 = &dev, .engine = &engine, .batch = b };
	/* The upstream clear operates on the whole private allocation,
	 * including pitch and page padding. MTL uncached MOCS, system RAM. */
	if (!r)
		return !emit_clear(&rq, b->dst.address, b->dst.pages * PAGE_SIZE, color, false);
	if (!r->width || !r->height || r->x >= b->dst.width || r->y >= b->dst.height ||
	    r->width > b->dst.width - r->x || r->height > b->dst.height - r->y)
		return false;
	unsigned start = b->used;
	if (fill) {
		if (emit_clear(&rq, b->dst.address, r->height * PAGE_SIZE, color, false))
			return false;
		/* Linear FAST_COLOR encodes byte pitch minus one. Retain the
		 * emitter's MOCS, memory type and aligned destination base. */
		u32 *cmd = &b->words[start];
		cmd[1] = (cmd[1] & XY_FAST_COLOR_BLT_MOCS_MASK) | (b->dst.pitch - 1);
		cmd[2] = (r->y << 16) | r->x;
		cmd[3] = ((r->y + r->height) << 16) | (r->x + r->width);
		return true;
	}
	if (emit_copy(&rq, b->dst.address, b->src.address, r->height * PAGE_SIZE))
		return false;
	/* Replace migration's 4K rows with linear XRGB8888 screen coordinates.
	 * Both packet addresses remain at the aligned object bases. */
	u32 *cmd = &b->words[start];
	cmd[1] = BLT_DEPTH_32 | b->dst.pitch;
	cmd[2] = (r->y << 16) | r->x;
	cmd[3] = ((r->y + r->height) << 16) | (r->x + r->width);
	cmd[6] = cmd[2];
	cmd[7] = b->src.pitch;
	return true;
}

bool
i915_blt_clear(struct i915_blt_batch *b, uint32_t color)
{
	return emit(b, NULL, color, true);
}

bool
i915_blt_fill(struct i915_blt_batch *b, struct os_framebuffer_damage rect, uint32_t color)
{
	return emit(b, &rect, color, true);
}

bool
i915_blt_copy(struct i915_blt_batch *b, struct os_framebuffer_damage rect)
{
	return emit(b, &rect, 0, false);
}

/* The opposite target is the last latched surface. The two private
 * objects have identical geometry and never overlap, even on a short drag. */
bool
i915_blt_move(struct i915_blt_batch *b, struct os_framebuffer_damage r, int16_t dx, int16_t dy)
{
	if (!b || (b->dst.address != I915_BLT_DST && b->dst.address != I915_BLT_DST2))
		return false;
	int64_t x = (int64_t)r.x - dx, y = (int64_t)r.y - dy;
	if (x < 0 || y < 0 || x + r.width > b->dst.width || y + r.height > b->dst.height)
		return false;
	unsigned start = b->used;
	if (!i915_blt_copy(b, r))
		return false;
	uint32_t *cmd = b->words + start;
	cmd[6] = ((uint32_t)y << 16) | (uint32_t)x;
	cmd[7] = b->dst.pitch;
	cmd[8] = b->dst.address == I915_BLT_DST ? I915_BLT_DST2 : I915_BLT_DST;
	return true;
}

bool
i915_blt_end(struct i915_blt_batch *b)
{
	if (!b || !b->ready || b->sealed || !b->used ||
	    b->used > sizeof(b->words) / sizeof(*b->words) - 2)
		return false;
	b->words[b->used++] = MI_BATCH_BUFFER_END;
	b->words[b->used++] = MI_NOOP;
	b->sealed = true;
	return true;
}
