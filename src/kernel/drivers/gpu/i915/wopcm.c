// SPDX-License-Identifier: BSD-2-Clause
/* Single-owner, boot-only MTL primary GT probe. IFWI owns partitioning
 * on devices with a separate media GT. Never program the lock registers. */
#include "kernel/timer.h"
#include "arch/x86_64/pci_resource.h"
#include "guc.h"
#include "scanout.h"
#include "i915_reg_defs.h"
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
	for (unsigned i = 0; i < 15; i++)
		base[(SOFT_SCRATCH(i).reg - GUC_STATUS.reg) / 4] = prep->writes[i].value;
	base[(GUC_SHIM_CONTROL.reg - GUC_STATUS.reg) / 4] = prep->writes[15].value;
	*uc->pm = prep->writes[16].value;
	for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
		base[(regs[i].reg - GUC_STATUS.reg) / 4] = dma->writes[i].value;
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
					bool bound = i915_guc_bind(uc->pool, uc->windows);
					g->pin_status = bound ? "GGTT pinned, DMA off" : "GGTT bind failed";
					/* Never free pages after losing proof of controller quiescence. */
					if (bound && (intel_uncore_read(uc, DMA_CTRL) ||
					    intel_uncore_read(uc, GUC_STATUS) != GS_MIA_IN_RESET))
						g->pin_status = "GT changed, pins retained";
					else if (bound && uc->upload)
						g->upload_status = upload_guc(uc, g);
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
	        DMA_GUC_WOPCM_OFFSET.reg - GUC_STATUS.reg + 4, &regs) &&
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
		    .owner = owner, .reset_request = request_reset ? rst : NULL,
		    .upload = upload, .write_regs = upload ? p : NULL, .pm = doorbell,
		    .pool = pool, .windows = windows};
		g->wopcm_status = sample(&uc, g);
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
