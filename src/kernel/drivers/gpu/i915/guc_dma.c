// SPDX-License-Identifier: BSD-2-Clause
/* Record drm-kmod uc_fw_xfer writes in RAM. No BAR or MMIO callbacks. */
#include "guc.h"
#include "arch/x86_64/pci_resource.h"
#include "i915_reg_defs.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_uc_fw_abi.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_reg.h.inc"

struct intel_uc_fw {
	struct { u64 start; } vma_res;
	u32 dma_start_offset, ucode_size;
};

#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)((x) >> 32))
#define GEM_BUG_ON(x) do { if (x) return false; } while (0)
#undef _MASKED_BIT_ENABLE
#define _MASKED_BIT_ENABLE(x) __MASKED_FIELD((x), (x))

static void
intel_uncore_write_fw(struct i915_guc_dma *record, i915_reg_t reg, u32 value)
{
	if (record->used < sizeof(record->writes) / sizeof(record->writes[0])) {
		record->writes[record->used].reg = reg.reg;
		record->writes[record->used].value = value;
	}
	record->used++;
}

bool
i915_guc_dma_build(struct i915_guc_dma *uncore, const struct i915_guc_info *g,
    u32 fw_addr, u32 rsa_addr)
{
	*uncore = (struct i915_guc_dma){0};
	/* Model the root GT slot in a 4 GiB GGTT. Reserve the low 8 MiB
	 * even on platforms with a smaller firmware partition. */
	if ((fw_addr | rsa_addr) & 4095U || fw_addr < (8U << 20) ||
	    rsa_addr < (8U << 20) || rsa_addr > fw_addr - 4096U ||
	    g->signature_bytes != 384 || g->dma_bytes <= sizeof(struct uc_css_header) ||
	    (g->dma_bytes & 3) || g->dma_bytes > (2U << 20) - g->signature_bytes)
		return false;
	unsigned pages = (g->dma_bytes + g->signature_bytes + 4095U) / 4096U;
	if (!arl_guc_fw_range(fw_addr / 4096U - 1, pages + 2))
		return false;

	struct intel_uc_fw image = {
		.vma_res.start = fw_addr,
		.ucode_size = g->dma_bytes - sizeof(struct uc_css_header),
	};
	const struct intel_uc_fw *uc_fw = &image;
	const u32 dst_offset = 0x2000, dma_flags = UOS_MOVE;
	u64 offset;
	intel_uncore_write_fw(uncore, UOS_RSA_SCRATCH(0), rsa_addr);
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_uc_fw.c.dma.inc"
	return uncore->used == 7;
}

#define SZ_8K (8U << 10)
#define SZ_64K (64U << 10)
#define SZ_1M (1U << 20)
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_fwif.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_log.c.inc"

_Static_assert(I915_GUC_LOG_PAGES * 4096 == 4096 + GUC_LOG_DEFAULT_CRASH_BUFFER_SIZE +
    GUC_LOG_DEFAULT_DEBUG_BUFFER_SIZE + GUC_LOG_DEFAULT_CAPTURE_BUFFER_SIZE,
    "GuC log state page and three release sections");

/* guc_init_params() and guc_prepare_xfer() for 8086:7d51 revision 3.
 * This RAM-only trace reserves an ADS address. Its contents still need
 * the runtime engine topology, register lists and golden contexts. */
bool
i915_guc_prepare(struct i915_guc_prepare *out, const struct i915_gt_info *gt,
    u32 log, u32 ads, bool scheduler)
{
	*out = (struct i915_guc_prepare){0};
	if (!gt || gt->estimated || gt->major != 12 || gt->release < 70 ||
	    gt->release > 74 || gt->uc_index != 9 || ((log | ads) & 4095U) ||
	    log < (8U << 20) || log > GUC_GGTT_TOP - I915_GUC_LOG_PAGES * 4096U ||
	    ads < log + I915_GUC_LOG_PAGES * 4096U || ads >= GUC_GGTT_TOP)
		return false;
	u32 params[GUC_CTL_MAX_DWORDS] = {0};
	/* Crash and debug sizes are in pages, capture is one MiB.
	 * The firmware encodes each count minus one. */
	params[GUC_CTL_LOG_PARAMS] = log | GUC_LOG_VALID | GUC_LOG_NOTIFY_ON_HALF_FULL |
	    GUC_LOG_CAPTURE_ALLOC_UNITS |
	    ((GUC_LOG_DEFAULT_CRASH_BUFFER_SIZE / 4096 - 1) << GUC_LOG_CRASH_SHIFT) |
	    ((GUC_LOG_DEFAULT_DEBUG_BUFFER_SIZE / 4096 - 1) << GUC_LOG_DEBUG_SHIFT);
	params[GUC_CTL_ADS] = (ads >> 12) << GUC_ADS_ADDR_SHIFT;
	params[GUC_CTL_FEATURE] = scheduler ? 0 : GUC_CTL_DISABLE_SCHEDULER;
	params[GUC_CTL_DEBUG] = GUC_LOG_DISABLED;
	params[GUC_CTL_DEVID] = 0x7d510003U;
	params[GUC_CTL_WA] = GUC_WA_RCS_CCS_SWITCHOUT | GUC_WA_ENABLE_TSC_CHECK_ON_RC6;
	if (gt->release == 70 && gt->step < 4)
		params[GUC_CTL_WA] |= GUC_WA_HOLD_CCS_SWITCHOUT | GUC_WA_PRE_PARSER;

	_Static_assert(GUC_CTL_MAX_DWORDS + 3 == sizeof(out->writes) / sizeof(out->writes[0]),
	    "scratch zero, parameter block, shim and doorbell");
	out->writes[0].reg = SOFT_SCRATCH(0).reg;
	for (unsigned i = 0; i < GUC_CTL_MAX_DWORDS; i++) {
		out->writes[i + 1].reg = SOFT_SCRATCH(i + 1).reg;
		out->writes[i + 1].value = params[i];
	}
	out->writes[15].reg = GUC_SHIM_CONTROL.reg;
	out->writes[15].value = GUC_ENABLE_READ_CACHE_LOGIC | GUC_ENABLE_READ_CACHE_FOR_SRAM_DATA |
	    GUC_ENABLE_READ_CACHE_FOR_WOPCM_DATA | GUC_ENABLE_MIA_CLOCK_GATING;
	out->writes[16].reg = GEN9_GT_PM_CONFIG.reg;
	out->writes[16].value = GT_DOORBELL_ENABLE;
	return true;
}
