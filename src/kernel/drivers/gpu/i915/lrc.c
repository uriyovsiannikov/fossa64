// SPDX-License-Identifier: BSD-2-Clause
/* Single fresh BCS0 image. The caller owns the GGTT mapping. */
#include <string.h>
#include "blt.h"
#include "kernel/errno.h"
#include "i915_reg_defs.h"
#include "upstream/drivers/gpu/drm/i915/gt/intel_gt_regs.h.inc"
#include "upstream/drivers/gpu/drm/i915/i915_reg.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_engine_regs.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_gpu_commands.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_lrc_reg.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_lrc.h.inc"

#define PAGE_SIZE 4096U
#define GRAPHICS_VER(ip) ((ip)->major)
#define offset_in_page(p) ((uintptr_t)(p) & (PAGE_SIZE - 1))
#define IS_ALIGNED(x, a) (((x) & ((a) - 1)) == 0)
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)((x) >> 32))
#define I915_DISPATCH_SECURE BIT(0)
#define IS_ERR(p) (!(p))
#define PTR_ERR(p) (-ENOSPC)

struct intel_engine_cs { u32 mmio_base; const struct i915_gt_info *i915; };
struct intel_context { u32 wa_bb_page, state; const struct intel_engine_cs *engine; };
#define LRC_STATE_OFFSET PAGE_SIZE
#define i915_ggtt_offset(state) (state)
static int lrc_ring_gpr0(const struct intel_engine_cs *engine)
{
	(void)engine;
	return 0x84; /* graphics IP >= 12.55 */
}
struct i915_request {
	struct intel_context *context;
	struct { u32 seqno; } fence;
	u32 *start, *next;
	u32 wa_tail, status;
};

static u32 lrc_indirect_bb(const struct intel_context *ce)
{
	return ce->state + ce->wa_bb_page * PAGE_SIZE;
}

#define GEM_BUG_ON(x) do { if (x) __builtin_trap(); } while (0)
#include "upstream/drivers/gpu/drm/i915/gt/intel_lrc.c.inc"
#include "upstream/drivers/gpu/drm/i915/gt/gen8_engine_cs.h.inc"

static u32 *intel_ring_begin(struct i915_request *rq, unsigned count)
{
	/* Reserve space for two flushes, interrupt, arbitration and WA tail. */
	return count <= PAGE_SIZE / sizeof(u32) - 12 ? rq->start : NULL;
}

#define intel_ring_advance(rq, cs) ((rq)->next = (cs))
#define intel_ring_offset(rq, cs) (((cs) - (rq)->start) * sizeof(u32))
#define hwsp_offset(rq) ((rq)->status)
#define assert_request_valid(rq) GEM_BUG_ON((rq)->wa_tail >= PAGE_SIZE / 2)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "upstream/drivers/gpu/drm/i915/gt/gen8_engine_cs.c.inc"
#pragma GCC diagnostic pop

/* intel_lrc.c setup_indirect_ctx_bb and setup_per_ctx_bb specialized
 * for primary BCS0. MTL has no flat CCS and its GSI offset is zero. */
static void
setup_bcs_workarounds(const struct intel_context *ce, u32 *const pages[])
{
	u32 *regs = pages[I915_LRC_REGS];
	u32 *start = pages[I915_LRC_INDIRECT];
	u32 *cs = gen12_emit_restore_scratch(ce, gen12_emit_timestamp_wa(ce, start));
	*cs++ = MI_LOAD_REGISTER_IMM(1) | MI_LRI_MMIO_REMAP_EN;
	*cs++ = GEN12_BCS0_AUX_INV.reg;
	*cs++ = AUX_INV;
	*cs++ = MI_SEMAPHORE_WAIT_TOKEN | MI_SEMAPHORE_REGISTER_POLL |
	    MI_SEMAPHORE_POLL | MI_SEMAPHORE_SAD_EQ_SDD;
	*cs++ = 0;
	*cs++ = GEN12_BCS0_AUX_INV.reg;
	*cs++ = 0;
	*cs++ = 0;
	while (offset_in_page(cs) % 64)
		*cs++ = MI_NOOP;
	regs[0x15] = lrc_indirect_bb(ce) | (u32)((cs - start) / 16);
	regs[0x17] = GEN12_CTX_RCS_INDIRECT_CTX_OFFSET_DEFAULT << 6;
	setup_predicate_disable_wa(ce, start + DG2_PREDICATE_RESULT_BB / sizeof(u32));

	cs = pages[I915_LRC_PER_CTX];
	if (ce->engine->i915->release <= 71) {
		/* Wa_16018031267 and Wa_16018063123. Remaining words are zero. */
		cs[0] = XY_FAST_COLOR_BLT_CMD | (16 - 2);
		cs[1] = REG_FIELD_PREP(XY_FAST_COLOR_BLT_MOCS_MASK, ce->engine->i915->uc_index << 1) | 0x3f;
		cs[3] = 4 << 16 | 1;
		cs[4] = I915_BLT_WA;
		cs[13] = 0x20004004;
		cs[14] = 0x10;
		cs += 16;
	}
	*cs = MI_BATCH_BUFFER_END;
	regs[0x13] = (lrc_indirect_bb(ce) + PAGE_SIZE) | PER_CTX_BB_FORCE | PER_CTX_BB_VALID;
}

bool
i915_lrc_build(const struct i915_gt_info *gt, u64 root, u32 base,
    u32 *const pages[], u32 seqno)
{
	if (!gt || gt->estimated || gt->major != 12 || gt->release < 70 ||
	    gt->release > 74 || gt->uc_index != 9 || !seqno || !pages ||
	    !root || root >= BIT_ULL(46) || !IS_ALIGNED(root, PAGE_SIZE) ||
	    !base || !IS_ALIGNED(base, PAGE_SIZE) ||
	    base > UINT32_MAX - I915_LRC_PAGES * PAGE_SIZE)
		return false;
	for (unsigned i = 0; i < I915_LRC_PAGES; i++) {
		if (!pages[i] || offset_in_page(pages[i]))
			return false;
		for (unsigned j = 0; j < i; j++)
			if (pages[i] == pages[j])
				return false;
	}
	for (unsigned i = 0; i < I915_LRC_PAGES; i++)
		memset(pages[i], 0, PAGE_SIZE);

	const struct intel_engine_cs engine = {BLT_RING_BASE, gt};
	struct intel_context ce = {I915_LRC_INDIRECT, base, &engine};
	u32 *regs = pages[I915_LRC_REGS];
	set_offsets(regs, dg2_xcs_offsets, &engine, true);
	const u32 control = CTX_CTRL_INHIBIT_SYN_CTX_SWITCH | CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT;
	regs[CTX_CONTEXT_CONTROL] = __MASKED_FIELD(control, control);
	regs[0x70 + 1] = STOP_RING << 16; /* lrc_ring_mi_mode for XeHP */
	regs[CTX_PDP0_UDW] = upper_32_bits(root);
	regs[CTX_PDP0_LDW] = lower_32_bits(root);
	regs[CTX_RING_START] = base + I915_LRC_RING * PAGE_SIZE;
	regs[CTX_RING_CTL] = RING_CTL_SIZE(PAGE_SIZE) | RING_VALID;
	setup_bcs_workarounds(&ce, pages);

	regs[CTX_RING_TAIL] = I915_BCS_FIRST_TAIL;
	return i915_lrc_copy_slot(pages[I915_LRC_RING], base, 0, seqno);
}

/* Prebuild distinct slots. Only the LRC tail is advanced at submission. */
static bool
emit_copy(u32 *ring, u32 base, unsigned offset, u32 batch, u32 seqno)
{
	_Static_assert(I915_BCS_STEPS * I915_BCS_RING_STRIDE <= PAGE_SIZE, "copy ring");
	if (!ring || offset_in_page(ring) || offset > PAGE_SIZE - I915_BCS_RING_STRIDE || !seqno ||
	    !base || !IS_ALIGNED(base, PAGE_SIZE) || base > UINT32_MAX - I915_LRC_PAGES * PAGE_SIZE)
		return false;
	struct intel_context ce = {I915_LRC_INDIRECT, base, NULL};
	struct i915_request rq = {
		.context = &ce, .fence.seqno = seqno,
		.start = ring + offset / sizeof(u32),
		.status = base + I915_LRC_STATUS * PAGE_SIZE,
	};
	if (xehp_emit_bb_start(&rq, batch, I915_BCS_BATCH_STRIDE, 0))
		return false;
	/* gen12_emit_fini_breadcrumb_xcs, without scheduler-specific waits. */
	u32 *cs = emit_xcs_breadcrumb(&rq, __gen8_emit_flush_dw(rq.next, 0, 0, 0));
	*cs++ = MI_USER_INTERRUPT;
	*cs++ = MI_ARB_ON_OFF | MI_ARB_ENABLE;
	u32 tail = intel_ring_offset(&rq, cs);
	gen8_emit_wa_tail(&rq, cs);
	return rq.wa_tail == I915_BCS_RING_STRIDE && tail == I915_BCS_FIRST_TAIL;
}

bool
i915_lrc_copy_slot(u32 *ring, u32 base, unsigned slot, u32 seqno)
{
	return slot < I915_BCS_STEPS && emit_copy(ring, base, slot * I915_BCS_RING_STRIDE,
	    I915_BLT_BATCH + slot * I915_BCS_BATCH_STRIDE, seqno);
}

bool
i915_lrc_frame_slot(u32 *ring, u32 base, unsigned slot, u32 seqno)
{
	/* A fresh LRC is zeroed, so every gap after the WA tail remains
	 * MI_NOOP, including the final padding before wrapping to slot 0. */
	_Static_assert(I915_FRAME_SLOTS * I915_FRAME_STRIDE == PAGE_SIZE &&
	    (unsigned)I915_FRAME_STRIDE >= I915_BCS_RING_STRIDE, "whole cache-aligned slots");
	return slot < I915_FRAME_SLOTS &&
	    emit_copy(ring, base, slot * I915_FRAME_STRIDE, I915_BLT_BATCH, seqno);
}

#include "guc_ct.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_fwif.h.inc"

/* Adapt the drm-kmod nonblocking send to an unpublished H2G slot. No hardware
 * tail publication, doorbell, or ownership transfer occurs in this trial. */
struct intel_guc {
	volatile u32 *ring;
	u32 *tail, head;
	u16 fence;
};

static int
guc_submission_send_busy_loop(struct intel_guc *guc, const u32 *action,
    u32 len, u32 reply_words, bool loop)
{
	if (reply_words || loop || len != 12 || action[0] != INTEL_GUC_ACTION_REGISTER_CONTEXT)
		return -EINVAL;
	return i915_ct_write(guc->ring, guc->head, guc->tail, guc->fence,
	    action, len, true) ? 0 : -ENOSPC;
}

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_submission.c.inc"

bool
i915_bcs_registration(volatile u32 *ring, u32 head, u32 *tail, u16 fence, u16 id, u32 base)
{
	if (id == UINT16_MAX || !IS_ALIGNED(base, PAGE_SIZE) || base < (8U << 20) ||
	    base > GUC_GGTT_TOP - I915_LRC_PAGES * PAGE_SIZE)
		return false;

	/* lrc_descriptor + lrc_update_regs for a fresh four-level PPGTT.
	 * BCS0 has no EU priority bits. A single LRC has no parallel WQ. */
	struct guc_ctxt_registration_info info = {
		.flags = CONTEXT_REGISTRATION_FLAG_KMD,
		.context_idx = id,
		.engine_class = GUC_BLITTER_CLASS,
		.engine_submit_mask = BIT(0),
		.hwlrca_lo = base | GEN8_CTX_VALID | GEN8_CTX_PRIVILEGE |
		    (INTEL_LEGACY_64B_CONTEXT << GEN8_CTX_ADDRESSING_MODE_SHIFT) |
		    CTX_DESC_FORCE_RESTORE,
	};
	struct intel_guc guc = {.ring = ring, .head = head, .tail = tail, .fence = fence};
	return !__guc_action_register_context_v70(&guc, &info, false);
}
