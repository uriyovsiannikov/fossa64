// SPDX-License-Identifier: BSD-2-Clause
/* Single fresh BCS0 image. All GGTT addresses refer to a private RAM model. */
#include <string.h>
#include "blt.h"
#include "kernel/errno.h"
#include "i915_reg_defs.h"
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
struct intel_context { u32 wa_bb_page, base; };
struct i915_request {
	struct intel_context *context;
	struct { u32 seqno; } fence;
	u32 *start, *next;
	u32 wa_tail, status;
};

static u32 lrc_indirect_bb(const struct intel_context *ce)
{
	return ce->base + ce->wa_bb_page * PAGE_SIZE;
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
	struct intel_context ce = {I915_LRC_INDIRECT, base};
	u32 *regs = pages[I915_LRC_REGS];
	set_offsets(regs, dg2_xcs_offsets, &engine, true);
	const u32 control = CTX_CTRL_INHIBIT_SYN_CTX_SWITCH | CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT;
	regs[CTX_CONTEXT_CONTROL] = __MASKED_FIELD(control, control);
	regs[0x70 + 1] = STOP_RING << 16; /* lrc_ring_mi_mode for XeHP */
	regs[CTX_PDP0_UDW] = upper_32_bits(root);
	regs[CTX_PDP0_LDW] = lower_32_bits(root);
	regs[CTX_RING_START] = base + I915_LRC_RING * PAGE_SIZE;
	regs[CTX_RING_CTL] = RING_CTL_SIZE(PAGE_SIZE) | RING_VALID;
	setup_predicate_disable_wa(&ce, pages[I915_LRC_INDIRECT] +
	    DG2_PREDICATE_RESULT_BB / sizeof(u32));

	regs[CTX_RING_TAIL] = I915_BCS_FIRST_TAIL;
	return i915_lrc_copy_slot(pages[I915_LRC_RING], base, 0, seqno);
}

/* Prebuild distinct slots. Only the LRC tail is advanced at submission. */
bool
i915_lrc_copy_slot(u32 *ring, u32 base, unsigned slot, u32 seqno)
{
	_Static_assert(I915_BCS_STEPS * I915_BCS_RING_STRIDE <= PAGE_SIZE, "copy ring");
	if (!ring || offset_in_page(ring) || slot >= I915_BCS_STEPS || !seqno ||
	    !base || !IS_ALIGNED(base, PAGE_SIZE) || base > UINT32_MAX - I915_LRC_PAGES * PAGE_SIZE)
		return false;
	struct intel_context ce = {I915_LRC_INDIRECT, base};
	struct i915_request rq = {
		.context = &ce, .fence.seqno = seqno,
		.start = ring + slot * (I915_BCS_RING_STRIDE / sizeof(u32)),
		.status = base + I915_LRC_STATUS * PAGE_SIZE,
	};
	if (xehp_emit_bb_start(&rq, I915_BLT_BATCH + slot * I915_BCS_BATCH_STRIDE, I915_BCS_BATCH_STRIDE, 0))
		return false;
	/* gen12_emit_fini_breadcrumb_xcs, without scheduler-specific waits. */
	u32 *cs = emit_xcs_breadcrumb(&rq, __gen8_emit_flush_dw(rq.next, 0, 0, 0));
	*cs++ = MI_USER_INTERRUPT;
	*cs++ = MI_ARB_ON_OFF | MI_ARB_ENABLE;
	u32 tail = intel_ring_offset(&rq, cs);
	gen8_emit_wa_tail(&rq, cs);
	return rq.wa_tail == I915_BCS_RING_STRIDE && tail == I915_BCS_FIRST_TAIL;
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
