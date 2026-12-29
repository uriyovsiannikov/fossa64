// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_BLT_H
#define I915_BLT_H

#include "kernel/i915.h"
#include "abi/framebuffer.h"

/* Addresses are offsets in a private BCS0 GPU address space. A batch
 * never accepts physical page addresses or user-supplied command words. */
struct i915_blt_surface {
	uint32_t address, pages, pitch, width, height;
};

struct i915_blt_batch {
	uint32_t words[1024];
	unsigned used;
	bool ready, sealed;
	struct i915_gt_info gt;
	struct i915_blt_surface src, dst;
};

#define I915_BLT_BATCH 0x00200000U
#define I915_BLT_WA    0x003ff000U
#define I915_BLT_SRC   0x04000000U
#define I915_BLT_DST   0x08000000U
#define I915_BLT_DST2  0x0c000000U

/* Two context pages followed by indirect and per-context workaround
 * pages, a one-page ring and a separate completion page. */
enum {
	I915_LRC_HWSP, I915_LRC_REGS, I915_LRC_INDIRECT, I915_LRC_PER_CTX,
	I915_LRC_RING, I915_LRC_STATUS, I915_LRC_PAGES
};
bool i915_lrc_build(const struct i915_gt_info *, uint64_t root, uint32_t base,
    uint32_t *const pages[], uint32_t seqno);

/* Encode a v70 BCS0 fast request in a private one-page H2G ring. */
bool i915_bcs_registration(volatile uint32_t *ring, uint32_t head, uint32_t *tail,
    uint16_t fence, uint16_t id, uint32_t base);

/* One full frame and two overlapping updates in the private 64x16 test. */
enum { I915_BCS_STEPS = 3, I915_BCS_BATCH_STRIDE = 64, I915_BCS_RING_STRIDE = 96, I915_BCS_FIRST_TAIL = 88 };
enum { I915_FRAME_STRIDE = 128, I915_FRAME_SLOTS = 4096 / I915_FRAME_STRIDE };
bool i915_lrc_frame_slot(uint32_t *ring, uint32_t base, unsigned slot, uint32_t seqno);
extern const struct os_framebuffer_damage i915_bcs_damage[I915_BCS_STEPS];
bool i915_lrc_copy_slot(uint32_t *ring, uint32_t base, unsigned slot, uint32_t seqno);
struct i915_buffer;
struct shm_object;
enum { I915_BCS_SRC_PAGE = 7, I915_BCS_DST_PAGE, I915_BCS_WA_PAGE, I915_BCS_DATA_PAGES, I915_BCS_PAGES = I915_BCS_DATA_PAGES + I915_LRC_PAGES };
bool i915_present_map(struct i915_buffer *, const struct i915_buffer *, const struct i915_buffer *);
bool i915_present_batch(struct i915_buffer *, const struct i915_blt_batch *);
bool i915_bcs_stage(const struct i915_buffer *, unsigned first, uint32_t lrc_base,
    const struct i915_gt_info *);
const char *i915_blt_trial(const struct i915_snapshot *, const struct i915_buffer *);
bool i915_blt_stage(struct i915_buffer *pool, const struct i915_buffer *pair,
    const struct i915_blt_batch *);

bool i915_blt_begin(struct i915_blt_batch *, const struct i915_gt_info *,
    struct i915_blt_surface src, struct i915_blt_surface dst);
bool i915_blt_clear(struct i915_blt_batch *, uint32_t color);
bool i915_blt_fill(struct i915_blt_batch *, struct os_framebuffer_damage, uint32_t color);
bool i915_blt_copy(struct i915_blt_batch *, struct os_framebuffer_damage rect);
bool i915_blt_move(struct i915_blt_batch *, struct os_framebuffer_damage, int16_t dx, int16_t dy);
bool i915_blt_present(struct i915_blt_batch *, const struct os_framebuffer_present *,
    const struct os_framebuffer_present *);
bool i915_partition_valid(const struct os_drm_compose *, uint32_t, uint32_t);
bool i915_stage_partition(struct i915_blt_batch *, struct i915_buffer *, const struct shm_object *,
    const struct os_framebuffer_present *, const struct os_framebuffer_present *,
    const struct os_drm_compose *, struct i915_flip_stats *);
bool i915_stage_frame(struct i915_blt_batch *, struct i915_buffer *, const struct shm_object *,
    const struct os_framebuffer_present *, const struct os_framebuffer_present *,
    bool seed, struct i915_flip_stats *);
bool i915_blt_end(struct i915_blt_batch *);

#endif
