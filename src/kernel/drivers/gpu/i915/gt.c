// SPDX-License-Identifier: BSD-2-Clause
/* Like drm-kmod intel_ipver_early_init(), use the always-on GMD_ID.
 * Do not touch forcewake, GuC state or engine doorbells here. */
#include "kernel/i915.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"
#include "i915_reg_defs.h"
#include "upstream/drivers/gpu/drm/i915/i915_reg.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/intel_gt_regs.h.inc"

void
i915_gt_probe(const struct pci_device_lease *owner, const struct pci_bar_resource *bar,
    struct i915_gt_info *gt)
{
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	uint32_t value = UINT32_MAX;
	*gt = (struct i915_gt_info){0};
	if (!pci_mmio_map_readonly(owner, bar, GMD_ID_GRAPHICS.reg, sizeof(value), &map))
		return;
	if (pci_mmio_lease_address(&map, &ptr))
		value = *(const volatile uint32_t *)ptr;
	if (!pci_mmio_release(&map) || value == UINT32_MAX)
		return;
	gt->major = REG_FIELD_GET(GMD_ID_ARCH_MASK, value);
	gt->release = REG_FIELD_GET(GMD_ID_RELEASE_MASK, value);
	gt->step = REG_FIELD_GET(GMD_ID_STEP, value);
	if (!gt->major) {
		/* Wa_22012778468: the MTL family may report a zero major.
		 * Expose the estimate, but don't enable command generation. */
		gt->major = 12;
		gt->release = 70;
		gt->estimated = true;
	}
	/* Same MTL MOCS selection as get_mocs_settings() in intel_mocs.c. */
	if (!gt->estimated && gt->major == 12 && gt->release >= 70 && gt->release <= 74)
		gt->uc_index = 9;
}
