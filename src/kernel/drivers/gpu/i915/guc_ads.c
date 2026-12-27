// SPDX-License-Identifier: BSD-2-Clause
/* Primary GT, BCS0-only RAM trial. Build the early ADS layout before
 * hardware-generated golden contexts or register lists are available. */
#include <string.h>
#include <linux/bits.h>
#include "guc.h"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_fwif.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/uc/intel_guc_ads.c.inc"

enum {
	ADS_PAGE = 4096,
	ADS_FIXED = (sizeof(struct __guc_ads_blob) + ADS_PAGE - 1) / ADS_PAGE,
	ADS_GOLDEN = ADS_FIXED,
	ADS_CAPTURE = ADS_GOLDEN + 2,
	ADS_PRIVATE = ADS_CAPTURE + 1,
};
/* Boot probe is single-owner. Keep the 21 KiB fixed ABI off the stack. */
static struct __guc_ads_blob blob;

unsigned
i915_guc_ads_pages(uint32_t bytes)
{
	/* Limit the optional boot allocation before rounding untrusted CSS data.
	 * The local image requests 8 MiB. Keep the entire pool below 32 MiB. */
	if (bytes > (16U << 20))
		return 0;
	return ADS_PRIVATE + (bytes + ADS_PAGE - 1) / ADS_PAGE;
}

const void *
i915_guc_ads_build(const struct i915_gt_info *gt, uint32_t private_bytes, size_t *length)
{
	*length = 0;
	if (!gt || gt->estimated || gt->major != 12 || gt->release < 70 ||
	    gt->release > 74 || !gt->doorbells_per_sqidi || gt->doorbells_per_sqidi > 256 ||
	    !i915_guc_ads_pages(private_bytes))
		return NULL;
	memset(&blob, 0, sizeof(blob));
	blob.ads.scheduler_policies = I915_GUC_ADS_BASE + offsetof(struct __guc_ads_blob, policies);
	blob.ads.gt_system_info = I915_GUC_ADS_BASE + offsetof(struct __guc_ads_blob, system_info);
	blob.policies.dpc_promote_time = GLOBAL_POLICY_DEFAULT_DPC_PROMOTE_TIME_US;
	blob.policies.max_num_work_items = GLOBAL_POLICY_MAX_NUM_WI;
	blob.policies.global_flags = GLOBAL_POLICY_DISABLE_ENGINE_RESET;
	blob.policies.is_valid = 1;

	memset(blob.system_info.mapping_table, GUC_MAX_INSTANCES_PER_CLASS,
	    sizeof(blob.system_info.mapping_table));
	blob.system_info.mapping_table[GUC_BLITTER_CLASS][0] = 0;
	blob.system_info.engine_enabled_masks[GUC_BLITTER_CLASS] = BIT(0);
	blob.system_info.generic_gt_sysinfo[GUC_GENERIC_GT_SYSINFO_DOORBELL_COUNT_PER_SQIDI] =
	    gt->doorbells_per_sqidi;

	/* GuC takes the full context base but only the engine state length,
	 * excluding the status page and the XeHP logical register header. */
	blob.ads.golden_context_lrca[GUC_BLITTER_CLASS] = I915_GUC_ADS_BASE + ADS_GOLDEN * ADS_PAGE;
	blob.ads.eng_state_size[GUC_BLITTER_CLASS] = ADS_PAGE - XEHP_LR_HW_CONTEXT_SIZE;
	const u32 empty = I915_GUC_ADS_BASE + ADS_CAPTURE * ADS_PAGE;
	for (unsigned i = 0; i < GUC_CAPTURE_LIST_INDEX_MAX; i++) {
		blob.ads.capture_global[i] = empty;
		for (unsigned j = 0; j < GUC_MAX_ENGINE_CLASSES; j++) {
			blob.ads.capture_class[i][j] = empty;
			blob.ads.capture_instance[i][j] = empty;
		}
	}
	if (private_bytes)
		blob.ads.private_data = I915_GUC_ADS_BASE + ADS_PRIVATE * ADS_PAGE;
	*length = sizeof(blob);
	return &blob;
}
