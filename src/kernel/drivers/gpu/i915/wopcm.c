// SPDX-License-Identifier: BSD-2-Clause
/* Single-owner, boot-only MTL primary GT probe. IFWI owns partitioning
 * on devices with a separate media GT. Never program the lock registers. */
#include "kernel/log.h"
#include "kernel/timer.h"
#include "kernel/vmm.h"
#include "arch/x86_64/pci_resource.h"
#include "guc.h"
#include "blt.h"
#include "scanout.h"
#include "i915_reg_defs.h"
#include "upstream/drivers/gpu/drm/i915/i915_reg.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_engine_regs.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_lrc_reg.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_gt_regs.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_reg.h.inc"

#define SZ_4K 4096U
#define SZ_8K (8U << 10)
#define SZ_16K (16U << 10)
#define SZ_32K (32U << 10)
#define SZ_2M (2U << 20)
#define SZ_8M (8U << 20)

/* MTL primary GT has RCS0, BCS0 and CCS0. VDBOX, VEBOX and GSC
 * belong to the separate media GT and are outside this lease. */
struct primary_wake {
	volatile u32 *gt, *render;
	const volatile u32 *gt_ack, *render_ack;
};

static bool
wake_matches(const struct primary_wake *w, bool asserted)
{
	u32 gt = *w->gt_ack, render = *w->render_ack;
	return gt != UINT32_MAX && render != UINT32_MAX &&
	    !!(gt & FORCEWAKE_KERNEL) == asserted &&
	    !!(render & FORCEWAKE_KERNEL) == asserted;
}

struct intel_uncore {
	const struct primary_wake *wake;
	bool lost, fits, idle_sample, reset_confirmed;
	struct i915_buffer *pool;
	struct i915_binding *windows;
	const struct pci_device_lease *owner;
	const struct pci_bar_resource *bar;
	bool authenticated, retired;
	u32 frame_seqno, completed_seqno, slot, sent, received;
	u64 frame_root;
	u16 fence;
	volatile u32 *reset_request, *write_regs, *pm;
	const struct i915_guc_upload *upload;
	const volatile u32 *regs, *reset;
	bool invalid, reset_seen;
};

/* Observers can skip the settle delay only if no reset was seen.
 * After issuing our own reset the first read may already show completion. */
#define RESET_DOMAINS (GEN6_GRDOM_FULL | GEN11_GRDOM_GUC)
static const char *
wait_reset(const volatile u32 *reset, const struct primary_wake *w, bool issued)
{
	u32 value = *reset;
	if (!issued && !(value & RESET_DOMAINS))
		return NULL;
	uint64_t start = timer_monotonic_ns(), settled = 0;
	bool cleared = false;
	for (unsigned i = 0; i < 100000; i++) {
		if (!wake_matches(w, true))
			return "forcewake lost";
		if (value == UINT32_MAX)
			return "invalid GDRST read";
		if (issued && (value & ~GEN11_GRDOM_GUC))
			return "concurrent GT reset";
		uint64_t now = timer_monotonic_ns();
		/* gen6_hw_domain_reset: 2 ms acknowledgement, 50 us settling. */
		if (!cleared) {
			if (now - start >= 2000000ULL)
				return "GT reset timeout";
			if (!(value & RESET_DOMAINS)) {
				cleared = true;
				settled = now;
			}
		} else if (value & RESET_DOMAINS) {
			return "GT reset restarted";
		} else if (now - settled >= 50000ULL) {
			return NULL;
		}
		__asm__ volatile ("pause");
		value = *reset;
	}
	return "GT reset poll limit";
}

static u32
intel_uncore_read(struct intel_uncore *uc, i915_reg_t reg)
{
	if (!wake_matches(uc->wake, true)) {
		uc->lost = uc->invalid = true;
		return UINT32_MAX;
	}
	if (*uc->reset & RESET_DOMAINS)
		uc->reset_seen = true;
	if (uc->invalid || uc->reset_seen) {
		uc->invalid = true;
		return UINT32_MAX;
	}
	u32 value = uc->regs[(reg.reg - GUC_STATUS.reg) / sizeof(u32)];
	if (value == UINT32_MAX)
		uc->invalid = true;
	return value;
}
#include "upstream/drivers/gpu/drm/i915/gt/intel_wopcm.c.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/abi/guc_errors_abi.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_fw.c.inc"

/* Only wait for boot after our own DMA has finished. */
static const char *
observe_load(struct intel_uncore *uc, const struct primary_wake *w, struct i915_guc_info *g, bool boot)
{
	uint64_t start = timer_monotonic_ns();
	bool transferring = false;
	for (unsigned i = 0; i < (boot ? 20000000U : 2000000U); i++) {
		if (!wake_matches(w, true))
			return "forcewake lost";
		u32 ctrl = intel_uncore_read(uc, DMA_CTRL);
		if (uc->invalid)
			return "invalid DMA read";
		if (boot && ctrl)
			return "DMA state changed";
		if (ctrl & START_DMA) {
			if (!(ctrl & UOS_MOVE) || (ctrl & HUC_UKERNEL))
				return "other DMA active";
			transferring = true;
			if (timer_monotonic_ns() - start >= 100000000ULL)
				return "DMA timeout";
			__asm__ volatile ("pause");
			continue;
		}

		u32 status;
		bool success = false;
		bool done = guc_load_done(uc, &status, &success);
		u32 after = intel_uncore_read(uc, DMA_CTRL);
		if (uc->invalid)
			return "invalid GT read";
		if (after != ctrl)
			return "DMA state changed";
		uc->idle_sample = !transferring && !ctrl && !status;
		g->bootrom = REG_FIELD_GET(GS_BOOTROM_MASK, status);
		g->ukernel = REG_FIELD_GET(GS_UKERNEL_MASK, status);
		g->auth = REG_FIELD_GET(GS_AUTH_STATUS_MASK, status);
		if ((status & GS_AUTH_STATUS_MASK) == GS_AUTH_STATUS_BAD ||
		    g->bootrom == INTEL_BOOTROM_STATUS_RSA_FAILED)
			return "authentication failed";
		if (done && !success)
			return "boot failure";
		if (boot && (!done || (status & GS_MIA_IN_RESET))) {
			if (timer_monotonic_ns() - start >= 3000000000ULL)
				return "boot timeout";
			__asm__ volatile ("pause");
			continue;
		}
		if (status & GS_MIA_IN_RESET)
			return "in reset";
		if (!done)
			return transferring ? "DMA finished, boot pending" : "not ready";
		uc->authenticated = boot && (status & GS_AUTH_STATUS_MASK) == GS_AUTH_STATUS_GOOD;
		return (status & GS_AUTH_STATUS_MASK) == GS_AUTH_STATUS_GOOD ?
		    "ready, authentication good" : "ready, authentication unconfirmed";
	}
	return boot ? "boot poll limit" : "DMA poll limit";
}

static const char *
check_layout(struct intel_uncore *uc, const struct primary_wake *w, struct i915_guc_info *g)
{
	u32 base = 0, size = 0;
	bool locked = __wopcm_regs_locked(uc, &base, &size);
	u32 shim = intel_uncore_read(uc, GUC_SHIM_CONTROL2);
	if (!uc->invalid)
		g->observed_load = observe_load(uc, w, g, false);
	if (uc->invalid)
		return "invalid GT read";
	if (!locked)
		return "missing firmware lock";
	/* As in intel_wopcm_init(), use the larger bound only for a
	 * pre-locked partition outside the driver's control. */
	u32 limit = (shim & GUC_IS_PRIVILEGED ? GEN11_WOPCM_SIZE : MAX_WOPCM_SIZE)
	    - ICL_WOPCM_HW_CTX_RESERVED;
	if (!base || !size || base > limit || size > limit - base)
		return "invalid partition";
	g->wopcm_base = base;
	g->wopcm_size = size;
	const u32 reserve = GUC_WOPCM_RESERVED + GUC_WOPCM_STACK_RESERVED;
	if (size < reserve || g->dma_bytes > size - reserve)
		return "firmware too large";
	uc->fits = true;
	return "locked, firmware fits";
}

static bool
wait_ack(const struct primary_wake *w, bool asserted)
{
	uint64_t start = timer_monotonic_ns();
	for (unsigned i = 0; i < 1000000; i++) {
		if (wake_matches(w, asserted))
			return true;
		if (timer_monotonic_ns() - start >= 50000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	return false;
}

/* intel_reset_guc() and __intel_uc_reset_hw() for MTL. Only the
 * explicit reset trial has a writable GDRST lease. No retries on MTL.
 * The probe must never take down a controller already owned by firmware. */
static const char *
reset_idle_guc(struct intel_uncore *uc, struct i915_guc_info *g)
{
	if (!uc->fits || uc->invalid || uc->reset_seen || !pci_arl_p_display_current(uc->owner))
		return "skipped, prerequisites unavailable";
	if (*uc->reset || intel_uncore_read(uc, DMA_CTRL))
		return "skipped, reset or DMA busy";
	u32 status = intel_uncore_read(uc, GUC_STATUS);
	if (status == GS_MIA_IN_RESET) {
		uc->reset_confirmed = true;
		return "already in reset";
	}
	if (status || !uc->idle_sample)
		return "skipped, controller state nonzero";
	klog("i915: issuing GuC-only reset\n");
	if (intel_uncore_read(uc, DMA_CTRL) || intel_uncore_read(uc, GUC_STATUS) ||
	    *uc->reset || !wake_matches(uc->wake, true))
		return "skipped, state changed";

	*uc->reset_request = GEN11_GRDOM_GUC;
	g->observed_load = NULL;
	const char *error = wait_reset(uc->reset, uc->wake, true);
	if (error)
		return error;
	status = intel_uncore_read(uc, GUC_STATUS);
	if (uc->invalid || !(status & GS_MIA_IN_RESET))
		return "MIA reset unconfirmed";
	g->observed_load = observe_load(uc, uc->wake, g, false);
	status = intel_uncore_read(uc, GUC_STATUS);
	if (uc->invalid || *uc->reset || intel_uncore_read(uc, DMA_CTRL) ||
	    !(status & GS_MIA_IN_RESET)) {
		g->observed_load = NULL;
		return "unstable post-reset state";
	}
	uc->reset_confirmed = true;
	return "MIA reset confirmed";
}

#include "guc_ct.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/abi/guc_klvs_abi.h.inc"

enum ct_state {
	CT_READY, CT_PENDING, CT_RESET, CT_DMA, CT_INVALID, CT_AUTH_FAILED, CT_FAILED
};

static enum ct_state
ct_sample(struct intel_uncore *uc, struct i915_frame_probe *p)
{
	bool success = false;
	p->polls++;
	p->dma = p->status = UINT32_MAX; /* Not sampled after an earlier failure. */
	p->reset = *uc->reset;
	if (p->reset)
		return CT_RESET;
	p->dma = intel_uncore_read(uc, DMA_CTRL);
	if (uc->invalid)
		return CT_INVALID;
	if (p->dma)
		return CT_DMA;
	bool done = guc_load_done(uc, &p->status, &success);
	if (uc->invalid)
		return CT_INVALID;
	if (p->status & GS_MIA_IN_RESET)
		return CT_RESET;
	if ((p->status & GS_AUTH_STATUS_MASK) != GS_AUTH_STATUS_GOOD ||
	    REG_FIELD_GET(GS_BOOTROM_MASK, p->status) == INTEL_BOOTROM_STATUS_RSA_FAILED)
		return CT_AUTH_FAILED;
	if (!done)
		return CT_PENDING;
	return success ? CT_READY : CT_FAILED;
}

static bool
ct_ready(struct intel_uncore *uc)
{
	struct i915_frame_probe p = {0};
	return ct_sample(uc, &p) == CT_READY;
}

/* Forcewake acknowledgement alone does not establish GuC readiness.
 * Only wait before submission, while authenticated and with DMA idle.
 * Never retry a command or attempt a reset with live scanout mappings. */
static const char *
frame_ready(struct intel_uncore *uc, struct i915_frame_probe *p)
{
	*p = (struct i915_frame_probe){0};
	uint64_t start = timer_monotonic_ns();
	do {
		switch (ct_sample(uc, p)) {
		case CT_READY: return NULL;
		case CT_RESET: return "GT or GuC reset before frame";
		case CT_DMA: return "GuC DMA busy before frame";
		case CT_INVALID: return uc->lost ? "frame forcewake lost" : "invalid frame MMIO";
		case CT_AUTH_FAILED: return "GuC authentication lost before frame";
		case CT_FAILED: return "GuC firmware fault before frame";
		case CT_PENDING: break;
		}
		__asm__ volatile ("pause");
	} while (p->polls < 100000 && timer_monotonic_ns() - start < 2000000ULL);
	return "GuC ready timeout before frame";
}

/* Boot has a single mailbox owner and holds both forcewake domains.
 * Match intel_guc_send_mmio's posting read and BUSY extension. Bound
 * RETRY too, and never replay an unanswered request. */
static const char *
ct_request(struct intel_uncore *uc, struct i915_guc_info *g,
    volatile u32 *notify, const u32 *msg, unsigned len, u32 expected)
{
	volatile u32 *scratch = notify +
	    (GEN11_SOFT_SCRATCH(0).reg - GEN11_GUC_HOST_INTERRUPT.reg) / 4;
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (!pci_arl_p_display_current(uc->owner) || !ct_ready(uc))
			return "GT unavailable";
		g->ct_reply = 0;
		for (unsigned i = 0; i < len; i++)
			scratch[i] = msg[i];
		if (scratch[len - 1] != msg[len - 1] || !ct_ready(uc))
			return "mailbox write failed";
		*notify = GUC_SEND_TRIGGER;
		uint64_t start = timer_monotonic_ns();
		bool busy = false;
		for (unsigned poll = 0; ; poll++) {
			if (!wake_matches(uc->wake, true) || *uc->reset)
				return "GT changed";
			u32 h = scratch[0];
			g->ct_reply = h;
			if (h == UINT32_MAX)
				return "invalid mailbox read";
			if (h & GUC_HXG_MSG_0_ORIGIN) {
				u32 type = REG_FIELD_GET(GUC_HXG_MSG_0_TYPE, h);
				if (type == GUC_HXG_TYPE_RESPONSE_SUCCESS) {
					if ((h & GUC_HXG_MSG_0_AUX) != expected || !ct_ready(uc))
						return "invalid acknowledgement";
					g->ct_acked++;
					return NULL;
				}
				if (type == GUC_HXG_TYPE_NO_RESPONSE_RETRY)
					break;
				if (type == GUC_HXG_TYPE_RESPONSE_FAILURE)
					return "request rejected";
				if (type != GUC_HXG_TYPE_NO_RESPONSE_BUSY)
					return "unexpected reply";
				if (!busy) {
					busy = true;
					start = timer_monotonic_ns();
				}
			} else if (busy || h != msg[0]) {
				return "mailbox changed";
			}
			if (poll >= 10000000 || timer_monotonic_ns() - start >=
			    (busy ? 1000000000ULL : 10000000ULL))
				return "reply timeout";
			__asm__ volatile ("pause");
		}
	}
	return "retry limit";
}

/* One synchronous exchange on freshly enabled CTBs. No IRQ consumer or
 * scheduler can race us. Leave unsolicited messages for a future consumer. */
static void
ct_sync(const volatile void *line)
{
	/* The staging flush already checked CLFLUSH and 64-byte cache lines.
	 * Publish CPU writes or discard stale reads of GuC-owned fields. */
	__asm__ volatile ("clflush (%0); mfence" : : "r"(line) : "memory");
}

#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_fwif.h.inc"

/* The resident test has its own pages immediately before the CT blob.
 * Never dereference a GPU-supplied address or assume physical adjacency. */
static volatile u32 *
bcs_page(const struct i915_buffer *pool, unsigned index)
{
	size_t first = pool->pinned - I915_GUC_CT_PAGES - I915_BCS_PAGES;
	return (void *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[first + index]);
}

static bool
bcs_data_matches(const struct i915_buffer *pool, unsigned completed)
{
	volatile u32 *src = bcs_page(pool, I915_BCS_SRC_PAGE);
	volatile u32 *dst = bcs_page(pool, I915_BCS_DST_PAGE);
	for (unsigned i = 0; i < SZ_4K / sizeof(u32); i++) {
		if (!(i % 16)) {
			ct_sync(src + i);
			ct_sync(dst + i);
		}
		u32 pattern = 0x7d510000U | i, expected = 0;
		unsigned x = i % 64, y = i / 64;
		for (unsigned j = 0; j < completed; j++) {
			const struct os_framebuffer_damage *r = &i915_bcs_damage[j];
			if (x >= r->x && x < r->x + r->width && y >= r->y && y < r->y + r->height)
				expected = pattern | (j << 12);
		}
		if (src[i] != (pattern | ((completed ? completed - 1 : 0) << 12)) ||
		    dst[i] != expected)
			return false;
	}
	return true;
}

static u32
bcs_seqno(const struct i915_buffer *pool)
{
	/* MI_FLUSH_DW_USE_GTT in the encoded address is a flag, not an offset. */
	volatile u32 *status = bcs_page(pool, I915_BCS_DATA_PAGES + I915_LRC_STATUS);
	ct_sync(status);
	return status[0];
}

static const char *
bcs_wait_copy(struct intel_uncore *uc, struct i915_guc_info *g)
{
	uint64_t start = timer_monotonic_ns();
	for (unsigned poll = 0; poll < 2000000; poll++) {
		if (!ct_ready(uc))
			return "GT changed during copy";
		u32 seqno = bcs_seqno(uc->pool);
		if (uc->frame_seqno && seqno == uc->frame_seqno) {
			g->copies_verified = 1;
			return "frame completed";
		}
		if (!uc->frame_seqno && seqno == g->copies_verified + 1) {
			if (!bcs_data_matches(uc->pool, seqno))
				return "copy data mismatch";
			g->copies_verified++;
			return seqno == 1 ? "4096 bytes verified" : "damage verified";
		}
		if (seqno != (uc->frame_seqno ? uc->completed_seqno : g->copies_verified))
			return "unexpected completion value";
		if (timer_monotonic_ns() - start >= 100000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	return "copy timeout";
}

/* As in guc_set_lrc_tail, publish the next tail only after the previous
 * breadcrumb and all pixels have been checked. The ring never wraps here. */
static bool
bcs_advance(struct intel_uncore *uc, unsigned slot)
{
	const struct i915_buffer *pool = uc->pool;
	volatile u32 *regs = bcs_page(pool, I915_BCS_DATA_PAGES + I915_LRC_REGS);
	volatile u32 *src = bcs_page(pool, I915_BCS_SRC_PAGE);
	if (!slot || slot >= I915_BCS_STEPS || bcs_seqno(pool) != slot)
		return false;
	for (unsigned i = 0; i < SZ_4K / sizeof(u32); i++) {
		src[i] = 0x7d510000U | (slot << 12) | i;
		if (i % 16 == 15)
			ct_sync(src + i);
	}
	ct_sync(regs);
	if (!ct_ready(uc) || regs[CTX_RING_TAIL] != I915_BCS_FIRST_TAIL +
	    (slot - 1) * I915_BCS_RING_STRIDE)
		return false;
	regs[CTX_RING_TAIL] = I915_BCS_FIRST_TAIL + slot * I915_BCS_RING_STRIDE;
	ct_sync(regs);
	return true;
}

/* G2H is contiguous in GGTT only. A single event can cross both a
 * physical page boundary and the end of the circular buffer. */
enum { G2H_PAGE_WORDS = SZ_4K / sizeof(u32), G2H_WORDS = 4 * G2H_PAGE_WORDS };

static volatile u32 *
g2h_word(const struct i915_buffer *pool, u32 cursor)
{
	cursor %= G2H_WORDS;
	size_t page = pool->pinned - 4 + cursor / G2H_PAGE_WORDS;
	volatile u32 *words = (void *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[page]);
	return words + cursor % G2H_PAGE_WORDS;
}

/* intel_workarounds.c bcs_engine_wa_init. Pair the per-context
 * fast-color BLT with round-robin arbitration while GT wake is held. */
static bool
bcs_arbitration(struct intel_uncore *uc)
{
	if (i915_boot_snapshot()->gt.release > 71)
		return true;
	struct pci_mmio_lease lease = {0};
	volatile void *ptr;
	if (!pci_mmio_map(uc->owner, uc->bar, ECOSKPD(BLT_RING_BASE).reg, 4, &lease))
		return false;
	bool ok = false;
	if (pci_mmio_lease_address(&lease, &ptr) && pci_arl_p_display_current(uc->owner) &&
	    ct_ready(uc)) {
		volatile u32 *reg = ptr;
		const u32 mask = XEHP_BLITTER_SCHEDULING_MODE_MASK;
		const u32 value = XEHP_BLITTER_ROUND_ROBIN_MODE;
		u32 old = *reg;
		if (old != UINT32_MAX && (old & mask) != value)
			*reg = __MASKED_FIELD(mask, value);
		ok = old != UINT32_MAX && (*reg & mask) == value;
	}
	return pci_mmio_release(&lease) && ok;
}

/* A tail snapshot can contain multiple messages. Validate the entire
 * snapshot before publishing a new head. Only log flush notifications
 * are unsolicited here (logging and relay disabled). Never treat one
 * as a scheduling acknowledgement or consume an unknown event. */
static const char *
context_events(struct intel_uncore *uc, struct i915_frame_probe *probe,
    const char *phase, u32 read, u32 tail, u32 expected, bool *done, u32 *notices)
{
	*done = false;
	*notices = 0;
	while (read != tail) {
		u32 available = (tail + G2H_WORDS - read) % G2H_WORDS;
		ct_sync(g2h_word(uc->pool, read));
		u32 header = *g2h_word(uc->pool, read);
		u32 len = header & GUC_CTB_MSG_0_NUM_DWORDS;
		u32 event = 0, data = 0;
		if (available >= 2 && len) {
			ct_sync(g2h_word(uc->pool, read + 1));
			event = *g2h_word(uc->pool, read + 1);
		}
		if (available >= 3 && len >= 2) {
			ct_sync(g2h_word(uc->pool, read + 2));
			data = *g2h_word(uc->pool, read + 2);
		}
		if (probe) {
			probe->phase = phase;
			probe->head = read;
			probe->tail = tail;
			probe->header = header;
			probe->hxg = event;
			probe->data = data;
		}
		if (!len || len >= available ||
		    (header & (GUC_CTB_MSG_0_FORMAT | GUC_CTB_MSG_0_RESERVED)))
			return "invalid context message length or format";
		u32 action = event & GUC_HXG_EVENT_MSG_0_ACTION;
		bool valid = (event & GUC_HXG_MSG_0_ORIGIN) &&
		    REG_FIELD_GET(GUC_HXG_MSG_0_TYPE, event) == GUC_HXG_TYPE_EVENT;
		if (valid && action == INTEL_GUC_ACTION_NOTIFY_FLUSH_LOG_BUFFER_TO_FILE &&
		    len == 1 && probe) {
			if (++*notices > 8 - probe->notices)
				return "too many GuC log notifications";
		} else {
			bool schedule = expected == INTEL_GUC_ACTION_SCHED_CONTEXT_MODE_DONE;
			u32 payload = schedule ? G2H_LEN_DW_SCHED_CONTEXT_MODE_SET :
			    G2H_LEN_DW_DEREGISTER_CONTEXT;
			if (valid && action == INTEL_GUC_ACTION_CONTEXT_RESET_NOTIFICATION)
				return "GuC context reset";
			if (valid && action == INTEL_GUC_ACTION_ENGINE_FAILURE_NOTIFICATION)
				return "GuC engine failure";
			if (!expected || *done)
				return "unexpected context message";
			if (!valid || action != expected || len != 1 + payload || data != 1)
				return schedule ? "invalid scheduling event" : "invalid deregistration event";
			*done = true;
		}
		read = (read + 1 + len) % G2H_WORDS;
	}
	return NULL;
}

/* Write only the next pair of cache lines. The previous request may
 * still be executing its interrupt and arbitration epilogue. */
static bool
advance_frame(struct intel_uncore *uc)
{
	volatile u32 *regs = bcs_page(uc->pool, I915_BCS_DATA_PAGES + I915_LRC_REGS);
	u32 *ring = (u32 *)bcs_page(uc->pool, I915_BCS_DATA_PAGES + I915_LRC_RING);
	unsigned next = (uc->slot + 1) % I915_FRAME_SLOTS;
	ct_sync(regs);
	if (regs[CTX_RING_TAIL] != uc->slot * I915_FRAME_STRIDE + I915_BCS_FIRST_TAIL ||
	    bcs_seqno(uc->pool) != uc->completed_seqno ||
	    !i915_lrc_frame_slot(ring, uc->upload->bcs_lrc, next, uc->frame_seqno))
		return false;
	for (unsigned i = 0; i < I915_FRAME_STRIDE; i += 64)
		ct_sync(ring + (next * I915_FRAME_STRIDE + i) / sizeof(u32));
	regs[CTX_RING_TAIL] = next * I915_FRAME_STRIDE + I915_BCS_FIRST_TAIL;
	ct_sync(regs);
	uc->slot = next;
	return true;
}

enum context_op { BOOT_TRIAL, OPEN_FRAME, NEXT_FRAME, CLOSE_FRAMES };

enum { REGISTER, ENABLE, UPDATE1, UPDATE2, DISABLE, DEREGISTER };
static const char *const phases[] = {"register", "enable", "update1", "update2", "disable", "deregister"};

struct context_request {
	volatile struct guc_ct_buffer_desc *tx, *rx;
	u32 previous, cursor, read;
	unsigned phase;
	uint64_t start;
};

/* Single BSP owner. These descriptors belong to the retained CT pool. */
static struct context_request live_request;

static const char *
wait_context(struct intel_uncore *uc, struct i915_frame_probe *probe,
    struct context_request *request)
{
	volatile struct guc_ct_buffer_desc *tx = request->tx, *rx = request->rx;
	u32 previous = request->previous, cursor = request->cursor, read = request->read;
	unsigned phase = request->phase;
	uint64_t start = request->start;
	bool schedule = phase == ENABLE || phase == DISABLE;
	bool update = phase == UPDATE1 || phase == UPDATE2;
	for (unsigned poll = 0; ; poll++) {
		if (!ct_ready(uc))
			return "GT changed during context request";
		ct_sync(tx);
		ct_sync(rx);
		u32 head = tx->head, tail = rx->tail;
		if (tx->status || rx->status || tx->tail != cursor ||
		    (head != previous && head != cursor) || rx->head != read ||
		    tail >= 4 * SZ_4K / sizeof(u32))
			return "invalid context descriptor";
		if (tail != read) {
			u32 expected = schedule ? INTEL_GUC_ACTION_SCHED_CONTEXT_MODE_DONE :
			    phase == DEREGISTER ? INTEL_GUC_ACTION_DEREGISTER_CONTEXT_DONE : 0;
			bool done;
			u32 notices;
			const char *error = context_events(uc, probe, phases[phase], read, tail,
			    expected, &done, &notices);
			if (error)
				return error;
			if (!done || head == cursor) {
				read = tail;
				rx->head = read;
				ct_sync(rx);
				if (probe)
					probe->notices += notices;
				if (done)
					break;
			}
		}
		if ((phase == REGISTER || update) && head == cursor)
			break;
		if (poll >= 2000000 || timer_monotonic_ns() - start >= 100000000ULL) {
			static const char *const errors[] = {"registration timeout",
			    "enable timeout", "update timeout", "update timeout", "disable timeout", "deregistration timeout"};
			return errors[phase];
		}
		__asm__ volatile ("pause");
	}
	request->read = read;
	return NULL;
}

/* One outstanding fast request. Registration has no reply. For a single
 * LRC with a populated ring, MODE_SET(ENABLE) also submits the batch.
 * Requests and events span at most two lines each, including ring wrap. */
static const char *
bcs_exchange(struct intel_uncore *uc, struct i915_guc_info *g, volatile u32 *notify,
    volatile struct guc_ct_buffer_desc *tx, volatile struct guc_ct_buffer_desc *rx,
    volatile u32 *send, struct i915_frame_probe *probe, enum context_op op)
{
	bool frame = op != BOOT_TRIAL;
	unsigned first_phase = op == NEXT_FRAME ? UPDATE1 : op == CLOSE_FRAMES ? DISABLE : REGISTER;
	unsigned last_phase = op == OPEN_FRAME ? ENABLE : op == NEXT_FRAME ? UPDATE1 : DEREGISTER;
	uc->retired = false;
	u16 fence = frame ? uc->fence : 2;
	bool copy = uc->upload->copy_bcs;
	u32 previous = frame ? uc->sent : 3, cursor = frame ? uc->sent : 16;
	u32 read = frame ? uc->received : 2;
	if (!frame && copy && (uc->pool->pinned < I915_GUC_CT_PAGES + I915_BCS_PAGES ||
	    bcs_seqno(uc->pool) || !bcs_data_matches(uc->pool, 0)))
		return "copy preflight failed";
	if (first_phase == REGISTER && copy && !bcs_arbitration(uc))
		return "BCS0 arbitration unavailable";
	for (unsigned phase = first_phase; phase <= last_phase; phase++) {
		if (!frame && phase == REGISTER)
			klog("i915: BCS0 registering context\n");
		bool schedule = phase == ENABLE || phase == DISABLE;
		bool update = phase == UPDATE1 || phase == UPDATE2;
		if (update && !frame && (!uc->upload->damage_bcs || g->copies_verified != phase - ENABLE))
			continue;
		if (schedule && !copy)
			continue;
		ct_sync(tx);
		ct_sync(rx);
		if (!pci_arl_p_display_current(uc->owner) || !ct_ready(uc) ||
		    tx->status || rx->status || tx->head != previous ||
		    tx->tail != previous || rx->head != read)
			return "context queues changed";
		u32 pending = rx->tail;
		if (pending >= G2H_WORDS)
			return "invalid pending context tail";
		if (pending != read) {
			bool done;
			u32 notices;
			const char *error = context_events(uc, probe, phases[phase], read, pending, 0, &done, &notices);
			if (error)
				return error;
			read = pending;
			rx->head = read;
			ct_sync(rx);
			if (probe)
				probe->notices += notices;
		}
		if (phase == REGISTER && frame) {
			if (!++fence)
				fence = 1;
			if (!i915_bcs_registration(send, previous, &cursor, fence, 1, uc->upload->bcs_lrc))
				return "registration encoding failed";
			ct_sync(send + previous);
			ct_sync(send + (cursor + I915_H2G_WORDS - 1) % I915_H2G_WORDS);
		} else if (phase != REGISTER) {
			const u32 action[] = {
				update ? INTEL_GUC_ACTION_SCHED_CONTEXT :
				schedule ? INTEL_GUC_ACTION_SCHED_CONTEXT_MODE_SET :
				    INTEL_GUC_ACTION_DEREGISTER_CONTEXT, 1,
				phase == ENABLE ? GUC_CONTEXT_ENABLE : GUC_CONTEXT_DISABLE
			};
			if (!++fence)
				fence = 1;
			if (!i915_ct_write(send, previous, &cursor, fence,
			    action, schedule ? 3 : 2, true))
				return "context encoding failed";
			ct_sync(send + previous);
			ct_sync(send + (cursor + I915_H2G_WORDS - 1) % I915_H2G_WORDS);
			if (update && frame && !advance_frame(uc))
				return "display ring advance failed";
			if (update && !frame && !bcs_advance(uc, g->copies_verified)) {
				g->copy_status = "ring advance failed";
				cursor = previous;
				phase = UPDATE2;
				continue;
			}
		}
		if (!frame && (phase == ENABLE || update)) {
			klog("i915: BCS0 submitting test batch ");
			klog_u64(g->copies_verified + 1);
			klog("\n");
		}
		if (!ct_ready(uc))
			return "GT unavailable before context request";
		if (phase == ENABLE)
			g->copy_status = "enable issued, completion unknown";
		if (update)
			g->copy_status = "update issued, completion unknown";
		tx->tail = cursor;
		ct_sync(tx);
		*notify = GUC_SEND_TRIGGER;
		uint64_t start = timer_monotonic_ns();
		struct context_request request = {tx, rx, previous, cursor, read, phase, start};
		/* Hand off only the final live submission. Registration, boot
		 * trials and teardown still consume their replies inline. */
		if ((op == OPEN_FRAME || op == NEXT_FRAME) && phase == last_phase) {
			live_request = request;
			uc->fence = fence;
			return NULL;
		}
		const char *error = wait_context(uc, probe, &request);
		if (error)
			return error;
		read = request.read;
		previous = cursor;
		/* Boot continues through teardown. Live errors stop further submissions. */
		if (phase == ENABLE || update)
			g->copy_status = bcs_wait_copy(uc, g);
	}
	uc->retired = last_phase == DEREGISTER;
	uc->sent = cursor;
	uc->received = read;
	uc->fence = fence;
	return frame ? NULL : "deregistration confirmed, execution off";
}

/* A valid reply proves that the GuC read the request. The H2G head
 * and the G2H reply are published on different cache lines. Wait for
 * retirement without reissuing the request or consuming another event. */
static const char *
ct_log_retired(struct intel_uncore *uc, struct i915_guc_info *g,
    volatile struct guc_ct_buffer_desc *tx, volatile struct guc_ct_buffer_desc *rx,
    u32 cursor)
{
	uint64_t start = timer_monotonic_ns();
	for (unsigned poll = 1; ; poll++) {
		ct_sync(tx);
		ct_sync(rx);
		g->ct_boot.polls = poll;
		g->ct_boot.tx_head = tx->head;
		g->ct_boot.tx_tail = tx->tail;
		g->ct_boot.tx_status = tx->status;
		g->ct_boot.rx_head = rx->head;
		g->ct_boot.rx_tail = rx->tail;
		g->ct_boot.rx_status = rx->status;
		if (!ct_ready(uc))
			return "pinned, GT changed after log control";
		if (g->ct_boot.tx_status || g->ct_boot.rx_status ||
		    g->ct_boot.tx_tail != cursor || g->ct_boot.rx_head != 2 ||
		    g->ct_boot.rx_tail < 2 || g->ct_boot.rx_tail >= G2H_WORDS ||
		    (g->ct_boot.tx_head && g->ct_boot.tx_head != cursor))
			return "pinned, invalid CT descriptor after log control";
		if (g->ct_boot.rx_tail != 2) {
			/* Only inspect the next header, never advance past it. */
			volatile u32 *next = g2h_word(uc->pool, 2);
			ct_sync(next);
			g->ct_boot.header = next[0];
			if (g->ct_boot.rx_tail >= 4)
				g->ct_boot.hxg = next[1];
			return "pinned, pending G2H after log control";
		}
		if (g->ct_boot.tx_head == cursor)
			return NULL;
		if (poll >= 2000000 || timer_monotonic_ns() - start >= 100000000ULL)
			return "pinned, H2G head timeout after log control";
		__asm__ volatile ("pause");
	}
}

static const char *
ct_exchange(struct intel_uncore *uc, struct i915_guc_info *g, volatile u32 *notify)
{
	const struct i915_buffer *pool = uc->pool;
	if (!pool->bound || pool->pinned < I915_GUC_CT_PAGES ||
	    !pci_arl_p_display_current(uc->owner) || !ct_ready(uc))
		return "transport unavailable";

	/* GGTT adjacency does not imply physical adjacency. The trial uses
	 * two cache lines of H2G and one of G2H. */
	size_t first = pool->pinned - I915_GUC_CT_PAGES;
	uintptr_t base = vmm_hhdm_offset();
	volatile u8 *desc = (void *)(base + pool->object->pages[first]);
	volatile struct guc_ct_buffer_desc *tx = (volatile void *)desc;
	volatile struct guc_ct_buffer_desc *rx = (volatile void *)(desc + 2048);
	volatile u32 *send = (void *)(base + pool->object->pages[first + 1]);
	volatile u32 *recv = (void *)(base + pool->object->pages[first + 2]);
	ct_sync(tx);
	ct_sync(rx);
	if (tx->status || rx->status || tx->head || tx->tail || rx->head || rx->tail)
		return "queues not empty";

	/* drm-kmod guc_action_control_log(false, false, 0). Preserve the
	 * disabled log level. Fence 1 is unique for this boot-only request. */
	const u32 action[] = { INTEL_GUC_ACTION_UK_LOG_ENABLE_LOGGING, 0 };
	u32 cursor = 0;
	if (!i915_ct_write(send, 0, &cursor, 1, action, 2, false))
		return "cannot encode log control";
	ct_sync(send);
	if (!ct_ready(uc))
		return "GT changed before send";
	tx->tail = cursor;
	ct_sync(tx);
	*notify = GUC_SEND_TRIGGER;
	uint64_t start = timer_monotonic_ns();
	for (unsigned i = 0; i < 2000000; i++) {
		if (!ct_ready(uc))
			return "GT changed during exchange";
		ct_sync(rx);
		ct_sync(tx);
		u32 tail = rx->tail;
		if (rx->status || tx->status || tx->tail != cursor || tx->head > cursor ||
		    rx->head || tail >= 4 * SZ_4K / sizeof(u32))
			return "invalid queue descriptor";
		if (tail) {
			ct_sync(recv);
			u32 header = recv[0];
			if (tail < GUC_CTB_HXG_MSG_MIN_LEN ||
			    (header & (GUC_CTB_MSG_0_FORMAT | GUC_CTB_MSG_0_RESERVED)) ||
			    (header & GUC_CTB_MSG_0_NUM_DWORDS) != 1)
				return "invalid response frame";
			if (REG_FIELD_GET(GUC_CTB_MSG_0_FENCE, header) != 1)
				return "unexpected fence";
			u32 reply = recv[1];
			g->ct_response = reply;
			u32 type = REG_FIELD_GET(GUC_HXG_MSG_0_TYPE, reply);
			if (!(reply & GUC_HXG_MSG_0_ORIGIN) ||
			    (type != GUC_HXG_TYPE_RESPONSE_SUCCESS &&
			    type != GUC_HXG_TYPE_RESPONSE_FAILURE &&
			    type != GUC_HXG_TYPE_NO_RESPONSE_RETRY))
				return "unexpected HXG response";
			rx->head = 2;
			ct_sync(rx);
			if (type == GUC_HXG_TYPE_RESPONSE_FAILURE)
				return "log control rejected";
			if (type == GUC_HXG_TYPE_NO_RESPONSE_RETRY)
				return "retry requested";
			if (reply & GUC_HXG_MSG_0_AUX)
				return "unexpected response data";
			if (g->bcs_lrc) {
				/* The 13-word request fits in the remainder of cache line
				 * zero. Keep the shared tail at 3 while scheduling is off. */
				const char *error = ct_log_retired(uc, g, tx, rx, cursor);
				if (error) {
					g->bcs_status = error;
				} else if (i915_bcs_registration(send, cursor, &cursor,
				    2, 1, g->bcs_lrc) && cursor == 16) {
					ct_sync(send);
					g->bcs_status = uc->upload->register_bcs ?
					    bcs_exchange(uc, g, notify, tx, rx, send, NULL, BOOT_TRIAL) :
					    "pinned, registration staged, submission off";
				} else {
					g->bcs_status = "pinned, registration encoding failed";
				}
			}
			return "log control acknowledged";
		}
		if (timer_monotonic_ns() - start >= 100000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	return "response timeout";
}

static const char *
ct_enable(struct intel_uncore *uc, struct i915_guc_info *g)
{
	/* intel_guc_ct_enable registers receive first. Two 2 KiB descriptors
	 * share page zero, followed by one send and four receive pages. */
	_Static_assert(I915_GUC_CT_PAGES == 1 + 1 + 4, "CT blob layout");
	_Static_assert(HOST2GUC_SELF_CFG_REQUEST_MSG_LEN == GEN11_SOFT_SCRATCH_COUNT,
	    "primary mailbox size");
	u32 base = uc->upload->ct_base;
	const struct { u32 key, len, value; } cfg[] = {
		{ GUC_KLV_SELF_CFG_G2H_CTB_DESCRIPTOR_ADDR_KEY, 2, base + 2048 },
		{ GUC_KLV_SELF_CFG_G2H_CTB_ADDR_KEY, 2, base + 2 * SZ_4K },
		{ GUC_KLV_SELF_CFG_G2H_CTB_SIZE_KEY, 1, 4 * SZ_4K },
		{ GUC_KLV_SELF_CFG_H2G_CTB_DESCRIPTOR_ADDR_KEY, 2, base },
		{ GUC_KLV_SELF_CFG_H2G_CTB_ADDR_KEY, 2, base + SZ_4K },
		{ GUC_KLV_SELF_CFG_H2G_CTB_SIZE_KEY, 1, SZ_4K },
	};
	struct pci_mmio_lease mailbox = {0};
	volatile void *ptr;
	if (!pci_mmio_map(uc->owner, uc->bar, GEN11_GUC_HOST_INTERRUPT.reg,
	    GEN11_SOFT_SCRATCH(3).reg + 4 - GEN11_GUC_HOST_INTERRUPT.reg, &mailbox))
		return "mailbox mapping failed";
	const char *error = "mailbox unavailable";
	if (pci_mmio_lease_address(&mailbox, &ptr)) {
		for (unsigned i = 0; i < sizeof(cfg) / sizeof(cfg[0]); i++) {
			const u32 msg[] = { GUC_ACTION_HOST2GUC_SELF_CFG,
			    (cfg[i].key << 16) | cfg[i].len, cfg[i].value, 0 };
			error = ct_request(uc, g, ptr, msg, HOST2GUC_SELF_CFG_REQUEST_MSG_LEN, 1);
			if (error)
				goto out;
		}
		const u32 enable[] = { GUC_ACTION_HOST2GUC_CONTROL_CTB, GUC_CTB_CONTROL_ENABLE };
		error = ct_request(uc, g, ptr, enable, HOST2GUC_CONTROL_CTB_REQUEST_MSG_LEN, 0);
		if (!error)
			g->ct_exchange = ct_exchange(uc, g, ptr);
	}
out:
	if (!pci_mmio_release(&mailbox))
		return "mailbox release failed";
	return error ? error : "enabled, submission off";
}

static bool
upload_idle(struct intel_uncore *uc)
{
	return pci_arl_p_display_current(uc->owner) && !*uc->reset &&
	    intel_uncore_read(uc, GUC_STATUS) == GS_MIA_IN_RESET &&
	    !intel_uncore_read(uc, DMA_CTRL);
}

/* intel_guc_write_params, guc_prepare_xfer and uc_fw_xfer. Only use
 * fixed MMIO destinations, independent of the staged firmware bytes. */
static const char *
upload_guc(struct intel_uncore *uc, struct i915_guc_info *g)
{
	const struct i915_guc_prepare *prep = &uc->upload->prep;
	const struct i915_guc_dma *dma = &uc->upload->dma;
	const i915_reg_t regs[] = { UOS_RSA_SCRATCH(0), DMA_ADDR_0_LOW,
	    DMA_ADDR_0_HIGH, DMA_ADDR_1_LOW, DMA_ADDR_1_HIGH, DMA_COPY_SIZE };
	if (!upload_idle(uc))
		return "skipped, GT changed";

	volatile u32 *base = uc->write_regs;
	/* guc_ggtt_invalidate(): the firmware and ADS PTEs were installed
	 * after reset, before CT exists. Use the Gen12 MMIO path once. */
	base[(GEN12_GUC_TLB_INV_CR.reg - GUC_STATUS.reg) / 4] = GEN12_GUC_TLB_INV_CR_INVALIDATE;
	for (unsigned i = 0; i <= GUC_CTL_MAX_DWORDS; i++)
		base[(SOFT_SCRATCH(i).reg - GUC_STATUS.reg) / 4] = prep->writes[i].value;
	base[(GUC_SHIM_CONTROL.reg - GUC_STATUS.reg) / 4] = prep->writes[15].value;
	*uc->pm = prep->writes[16].value;
	for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
		base[(regs[i].reg - GUC_STATUS.reg) / 4] = dma->writes[i].value;
	klog("i915: starting GuC DMA bytes=");
	klog_u64(g->dma_bytes);
	klog("\n");
	if (!upload_idle(uc))
		return "aborted before DMA, GT changed";
	g->status = "firmware staged, DMA issued";
	g->pin_status = "GGTT pinned";
	g->observed_load = NULL;
	volatile u32 *ctrl = base + (DMA_CTRL.reg - GUC_STATUS.reg) / 4;
	*ctrl = dma->writes[6].value;
	uint64_t start = timer_monotonic_ns();
	bool complete = false;
	for (unsigned i = 0; i < 2000000; i++) {
		u32 value = intel_uncore_read(uc, DMA_CTRL);
		if (uc->invalid || (value & HUC_UKERNEL))
			return "DMA ownership lost";
		if (!(value & START_DMA)) {
			complete = true;
			break;
		}
		if (timer_monotonic_ns() - start >= 100000000ULL)
			break;
		__asm__ volatile ("pause");
	}
	/* Mask off only UOS_MOVE, even on timeout. Never retry or unpin. */
	if (*uc->reset || !wake_matches(uc->wake, true))
		return "GT changed during DMA";
	*ctrl = __MASKED_FIELD(UOS_MOVE, 0);
	if (!complete)
		return "DMA timeout";
	g->observed_load = observe_load(uc, uc->wake, g, true);
	if (uc->upload->ct_base && uc->authenticated && ct_ready(uc)) {
		klog("i915: GuC authenticated, configuring CT mailbox\n");
		g->ct_status = ct_enable(uc, g);
	}
	return "DMA complete";
}

static const char *
sample(struct intel_uncore *uc, struct i915_guc_info *g)
{
	/* A pre-existing kernel request isn't ours to drop. Only change bit 0. */
	const struct primary_wake *w = uc->wake;
	if (!wake_matches(w, false))
		return "forcewake busy";
	*w->gt = __MASKED_FIELD(FORCEWAKE_KERNEL, FORCEWAKE_KERNEL);
	*w->render = __MASKED_FIELD(FORCEWAKE_KERNEL, FORCEWAKE_KERNEL);
	const char *result = "forcewake timeout";
	if (wait_ack(w, true)) {
		bool idle = !*uc->reset;
		result = wait_reset(uc->reset, w, false);
		if (!result) {
			result = check_layout(uc, w, g);
			if (uc->reset_seen || (*uc->reset & RESET_DOMAINS)) {
				g->observed_load = NULL;
				g->wopcm_base = g->wopcm_size = 0;
				result = "GT reset during probe";
			} else if (uc->reset_request && idle) {
				g->reset_status = reset_idle_guc(uc, g);
				if (uc->pool && uc->reset_confirmed && pci_arl_p_display_current(uc->owner) &&
				    !intel_uncore_read(uc, DMA_CTRL) &&
				    intel_uncore_read(uc, GUC_STATUS) == GS_MIA_IN_RESET) {
					klog("i915: GuC reset confirmed, binding GGTT windows\n");
					bool bound = !intel_uncore_read(uc, DMA_CTRL) &&
					    intel_uncore_read(uc, GUC_STATUS) == GS_MIA_IN_RESET &&
					    i915_guc_bind(uc->pool, uc->windows);
					g->pin_status = bound ? "GGTT pinned, DMA off" : "GGTT bind failed";
					/* Never free pages after losing proof of controller quiescence. */
					if (bound && (intel_uncore_read(uc, DMA_CTRL) ||
					    intel_uncore_read(uc, GUC_STATUS) != GS_MIA_IN_RESET))
						g->pin_status = "GT changed, pins retained";
					else if (bound && uc->upload) {
						if (uc->upload->bcs_lrc) {
							g->bcs_lrc = uc->upload->bcs_lrc;
							g->bcs_status = "pinned, CT exchange required";
						}
						g->upload_status = upload_guc(uc, g);
					}
				}
			}
		}
		if (uc->lost || !wake_matches(w, true)) {
			g->observed_load = NULL;
			g->wopcm_base = g->wopcm_size = 0;
			result = "forcewake lost";
		}
	}
	/* Clear both requests even when just one domain acknowledged. */
	*w->render = __MASKED_FIELD(FORCEWAKE_KERNEL, 0);
	*w->gt = __MASKED_FIELD(FORCEWAKE_KERNEL, 0);
	return wait_ack(w, false) ? result : "forcewake release timeout";
}

/* One BSP presentation owner. Retain the successful boot mappings, but
 * hold forcewake from submission through completion. Both the PCI
 * lease and wake descriptor passed to the boot probe were stack values. */
static struct {
	struct intel_uncore uc;
	struct primary_wake wake;
	struct pci_device_lease owner;
	struct pci_bar_resource bar;
	struct pci_mmio_lease ack, req, regs, reset, mailbox;
	volatile u32 *notify;
	bool active;
} presenter;

bool
i915_bcs_claim(struct pci_device_lease *owner, struct pci_bar_resource *bar)
{
	if (!presenter.active || !pci_arl_p_display_current(&presenter.owner))
		return false;
	*owner = presenter.owner;
	*bar = presenter.bar;
	return true;
}

static const char *
finish_exchange(struct i915_flip_stats *stats, enum context_op op, const char *error)
{
	struct intel_uncore *uc = &presenter.uc;
	const struct primary_wake *w = uc->wake;
	live_request = (struct context_request){0};
	*w->render = __MASKED_FIELD(FORCEWAKE_KERNEL, 0);
	*w->gt = __MASKED_FIELD(FORCEWAKE_KERNEL, 0);
	if (!wait_ack(w, false))
		return "forcewake release timeout";
	if (error)
		return error;
	if (op == CLOSE_FRAMES) {
		stats->retirements++;
	} else {
		uc->completed_seqno = uc->frame_seqno;
		if (op == OPEN_FRAME)
			stats->registrations++;
		else {
			stats->updates++;
			if (!uc->slot)
				stats->wraps++;
		}
	}
	presenter.active = true;
	return NULL;
}

static const char *
frame_exchange(u64 root, struct i915_flip_stats *stats, enum context_op op)
{
	struct intel_uncore *uc = &presenter.uc;
	struct i915_frame_probe *probe = &stats->guc;
	if (!presenter.active)
		return "GuC channel inactive";
	/* Any uncertain completion poisons this channel. Never rebuild a live
	 * context, switch its PPGTT, or recycle its pinned memory on error. */
	presenter.active = false;
	if (!pci_arl_p_display_current(uc->owner) || !wake_matches(uc->wake, false) ||
	    (op != CLOSE_FRAMES && uc->frame_seqno == UINT32_MAX) ||
	    (op == NEXT_FRAME && root != uc->frame_root))
		return "context, PCI or forcewake preflight failed";
	if (op == OPEN_FRAME) {
		uc->slot = uc->completed_seqno = 0;
		uc->frame_root = root;
		u32 *image[I915_LRC_PAGES];
		for (unsigned i = 0; i < I915_LRC_PAGES; i++)
			image[i] = (u32 *)bcs_page(uc->pool, I915_BCS_DATA_PAGES + i);
		if (!i915_lrc_build(&i915_boot_snapshot()->gt, root, uc->upload->bcs_lrc,
		    image, ++uc->frame_seqno))
			return "LRC build failed";
		for (unsigned i = 0; i < I915_LRC_PAGES; i++)
			for (unsigned j = 0; j < SZ_4K / sizeof(u32); j += 16)
				__asm__ volatile ("clflush (%0)" :: "r"(image[i] + j) : "memory");
		__asm__ volatile ("mfence" ::: "memory");
	} else if (op == NEXT_FRAME) {
		uc->frame_seqno++;
	}

	const struct primary_wake *w = uc->wake;
	*w->gt = __MASKED_FIELD(FORCEWAKE_KERNEL, FORCEWAKE_KERNEL);
	*w->render = __MASKED_FIELD(FORCEWAKE_KERNEL, FORCEWAKE_KERNEL);
	const char *error = wait_ack(w, true) ? frame_ready(uc, probe) : "forcewake timeout";
	if (!error && bcs_seqno(uc->pool) != uc->completed_seqno)
		error = "stale frame breadcrumb";
	if (!error) {
		size_t first = uc->pool->pinned - I915_GUC_CT_PAGES;
		const u64 *pages = uc->pool->object->pages + first;
		uintptr_t base = vmm_hhdm_offset();
		volatile u8 *desc = (void *)(base + pages[0]);
		struct i915_guc_info result = {0};
		error = bcs_exchange(uc, &result, presenter.notify, (volatile void *)desc,
		    (volatile void *)(desc + 2048), (void *)(base + pages[1]), probe, op);
		if (!error && !ct_ready(uc))
			error = "GuC unavailable after frame";
	}
	if (!error && op != CLOSE_FRAMES)
		return NULL; /* Keep forcewake and the sole ring slot until finish. */
	return finish_exchange(stats, op, error);
}

const char *
i915_bcs_finish_frame(struct i915_flip_stats *stats)
{
	struct intel_uncore *uc = &presenter.uc;
	if (!live_request.tx)
		return "no pending frame";
	enum context_op op = live_request.phase == ENABLE ? OPEN_FRAME : NEXT_FRAME;
	const char *error = wait_context(uc, &stats->guc, &live_request);
	if (!error) {
		uc->sent = live_request.cursor;
		uc->received = live_request.read;
		struct i915_guc_info result = {0};
		const char *status = bcs_wait_copy(uc, &result);
		if (!result.copies_verified)
			error = status;
		else if (!ct_ready(uc))
			error = "GuC unavailable after frame";
	}
	return finish_exchange(stats, op, error);
}

const char *
i915_bcs_submit_frame(u64 root, struct i915_flip_stats *stats)
{
	return frame_exchange(root, stats, presenter.uc.retired ? OPEN_FRAME : NEXT_FRAME);
}

const char *
i915_bcs_end_frames(struct i915_flip_stats *stats)
{
	if (live_request.tx)
		return "frame still pending";
	if (!presenter.active || presenter.uc.retired)
		return NULL;
	return frame_exchange(0, stats, CLOSE_FRAMES);
}

void
i915_wopcm_probe(const struct pci_device_lease *owner, const struct pci_bar_resource *bar,
    struct i915_snapshot *s, bool request_reset, struct i915_buffer *pool,
    struct i915_binding *windows, const struct i915_guc_upload *upload)
{
	struct i915_guc_info *g = &s->guc;
	struct pci_mmio_lease ack = {0}, req = {0}, regs = {0}, reset = {0}, pm = {0};
	volatile void *doorbell = NULL;
	if (upload && (!request_reset || !pool || !windows))
		return;
	volatile void *a, *r, *p, *rst;
	if (request_reset)
		g->reset_status = "skipped, probe incomplete";
	if (!g->staged || !g->dma_bytes || s->gt.estimated || s->gt.major != 12 ||
	    s->gt.release < 70 || s->gt.release > 74 || s->gt.uc_index != 9 ||
	    !timer_tsc_frequency() || !pci_arl_p_display_current(owner)) {
		g->wopcm_status = "prerequisites unavailable";
		return;
	}
	g->wopcm_status = "GT mapping failed";
	if (pci_mmio_map_readonly(owner, bar, FORCEWAKE_ACK_RENDER_GEN9.reg,
	        FORCEWAKE_ACK_GT_MTL.reg - FORCEWAKE_ACK_RENDER_GEN9.reg + 4, &ack) &&
	    (request_reset ? pci_mmio_map : pci_mmio_map_readonly)(owner, bar, GEN6_GDRST.reg, 4, &reset) &&
	    (upload ? pci_mmio_map : pci_mmio_map_readonly)(owner, bar, GUC_STATUS.reg,
	        (upload ? GEN12_GUC_TLB_INV_CR.reg : DMA_GUC_WOPCM_OFFSET.reg) - GUC_STATUS.reg + 4, &regs) &&
	    (!upload || (pci_mmio_map(owner, bar, GEN9_GT_PM_CONFIG.reg, 4, &pm) &&
	        pci_mmio_lease_address(&pm, &doorbell))) &&
	    pci_mmio_map(owner, bar, FORCEWAKE_GT_GEN9.reg,
	        FORCEWAKE_RENDER_GEN9.reg - FORCEWAKE_GT_GEN9.reg + 4, &req) &&
	    pci_mmio_lease_address(&ack, &a) && pci_mmio_lease_address(&regs, &p) &&
	    pci_mmio_lease_address(&req, &r) && pci_mmio_lease_address(&reset, &rst) &&
	    pci_arl_p_display_current(owner)) {
		const struct primary_wake wake = {
			.gt = r, .render_ack = a,
			.render = (volatile u32 *)r +
			    (FORCEWAKE_RENDER_GEN9.reg - FORCEWAKE_GT_GEN9.reg) / 4,
			.gt_ack = (volatile u32 *)a +
			    (FORCEWAKE_ACK_GT_MTL.reg - FORCEWAKE_ACK_RENDER_GEN9.reg) / 4,
		};
		struct intel_uncore uc = {.regs = p, .reset = rst, .wake = &wake,
		    .owner = owner, .bar = bar, .reset_request = request_reset ? rst : NULL,
		    .upload = upload, .write_regs = upload ? p : NULL, .pm = doorbell,
		    .pool = pool, .windows = windows};
		if (upload)
			klog("i915: requesting GT and render forcewake for WOPCM check\n");
		g->wopcm_status = sample(&uc, g);
		if (upload && upload->present && uc.retired && g->copies_verified == I915_BCS_STEPS &&
		    !uc.lost && !uc.invalid && wake_matches(&wake, false) &&
		    pci_arl_p_display_current(owner) && pci_mmio_release(&pm)) {
			pm = (struct pci_mmio_lease){0};
			volatile void *ptr;
			if (pci_mmio_map(owner, bar, GEN11_GUC_HOST_INTERRUPT.reg, 4, &presenter.mailbox) &&
			    pci_mmio_lease_address(&presenter.mailbox, &ptr)) {
				presenter.owner = *owner;
				presenter.bar = *bar;
				presenter.wake = wake;
				presenter.uc = uc;
				presenter.uc.owner = &presenter.owner;
				presenter.uc.wake = &presenter.wake;
				presenter.uc.bar = &presenter.bar;
				presenter.uc.reset_request = presenter.uc.pm = presenter.uc.write_regs = NULL;
				presenter.ack = ack;
				presenter.req = req;
				presenter.regs = regs;
				presenter.reset = reset;
				presenter.notify = ptr;
				klog("i915: BCS0 boot copies verified, CT retained for display\n");
				presenter.active = true;
				return;
			}
			if (presenter.mailbox.generation)
				(void)pci_mmio_release(&presenter.mailbox);
		}
	}
	bool ok = !req.generation || pci_mmio_release(&req);
	if (pm.generation && !pci_mmio_release(&pm))
		ok = false;
	if (regs.generation && !pci_mmio_release(&regs))
		ok = false;
	if (reset.generation && !pci_mmio_release(&reset))
		ok = false;
	if (ack.generation && !pci_mmio_release(&ack))
		ok = false;
	if (!ok)
		g->wopcm_status = "GT mapping release failed";
}
