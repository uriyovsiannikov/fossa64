// SPDX-License-Identifier: BSD-2-Clause
#ifndef I915_GUC_H
#define I915_GUC_H
#include "kernel/i915.h"
#include <stddef.h>

#define I915_GUC_ADS_BASE 0x12000000U
unsigned i915_guc_ads_pages(uint32_t private_bytes);
/* Returned storage is valid until the next boot-time build. */
const void *i915_guc_ads_build(const struct i915_gt_info *, uint32_t base, uint32_t private_bytes,
    size_t *length);

enum { I915_GUC_LOG_PAGES = 275 };
struct i915_guc_prepare {
	struct { uint32_t reg, value; } writes[17];
};
bool i915_guc_prepare(struct i915_guc_prepare *, const struct i915_gt_info *,
    uint32_t log, uint32_t ads, bool scheduler);

struct i915_guc_dma {
	struct { uint32_t reg, value; } writes[7];
	unsigned used;
};
bool i915_guc_dma_build(struct i915_guc_dma *, const struct i915_guc_info *,
    uint32_t fw_addr, uint32_t rsa_addr);

enum { I915_GUC_CT_PAGES = 6 };
struct i915_guc_upload {
	uint32_t ct_base, bcs_lrc;
	bool register_bcs, copy_bcs, damage_bcs, present;
	struct i915_guc_prepare prep;
	struct i915_guc_dma dma;
};

struct i915_buffer;
struct i915_binding;
struct pci_bar_resource;
bool i915_bcs_claim(struct pci_device_lease *, struct pci_bar_resource *);
const char *i915_bcs_submit_frame(uint64_t root, struct i915_flip_stats *stats);
const char *i915_bcs_finish_frame(struct i915_flip_stats *stats);
const char *i915_bcs_end_frames(struct i915_flip_stats *stats);
void i915_guc_pin_trial(const struct pci_device_lease *, const struct pci_bar_resource *,
    const struct boot_info *, uint64_t gsm, struct i915_snapshot *, enum i915_probe_mode mode);
void i915_wopcm_probe(const struct pci_device_lease *, const struct pci_bar_resource *,
    struct i915_snapshot *, bool request_reset, struct i915_buffer *, struct i915_binding *,
    const struct i915_guc_upload *);
void i915_guc_trial(const struct boot_info *, struct i915_snapshot *);
bool i915_guc_parse(const void *, size_t, struct i915_guc_info *);
#endif
