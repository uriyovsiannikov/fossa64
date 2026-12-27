// SPDX-License-Identifier: BSD-2-Clause
/* Record drm-kmod uc_fw_xfer writes in RAM. No BAR or MMIO callbacks. */
#include "guc.h"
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
	if ((fw_addr | rsa_addr) & 4095U || fw_addr != GUC_GGTT_TOP ||
	    rsa_addr < (8U << 20) || rsa_addr > GUC_GGTT_TOP - 4096U ||
	    g->signature_bytes != 384 || g->dma_bytes <= sizeof(struct uc_css_header) ||
	    (g->dma_bytes & 3) || g->dma_bytes > (2U << 20) - g->signature_bytes)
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
