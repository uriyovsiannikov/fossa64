// SPDX-License-Identifier: BSD-2-Clause
/* Boot-time RAM trial only. No GT register access or DMA. */
#include <string.h>
#include "kernel/boot.h"
#include "kernel/vmm.h"
#include "guc.h"
#include "scanout.h"

/* Disjoint GGTT ranges in the RAM model. The primary firmware
 * window starts above the GuC address limit. Its signature needs a
 * second, GuC-visible mapping, with no adjacent firmware bytes. */
#define FW_BASE 0xfee00000U
#define RSA_BASE 0x10000000U
#define LOG_BASE 0x11000000U

static bool
stage_image(const struct i915_buffer *pool, const struct i915_guc_info *g,
    const uint8_t *src, const struct i915_gt_info *gt, const uint8_t *ads, size_t length)
{
	struct i915_guc_prepare prep;
	if (!i915_guc_prepare(&prep, gt, LOG_BASE, I915_GUC_ADS_BASE) ||
	    prep.writes[5].value != (I915_GUC_ADS_BASE >> 11))
		return false;
	struct i915_guc_dma dma;
	if (!i915_guc_dma_build(&dma, g, FW_BASE, RSA_BASE))
		return false;
	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned pages = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	unsigned first_ads = pages + 1 + I915_GUC_LOG_PAGES;
	if (pool->pinned != first_ads + i915_guc_ads_pages(g->private_bytes) || dma.writes[0].value != RSA_BASE ||
	    dma.writes[1].value != FW_BASE || dma.writes[2].value ||
	    dma.writes[5].value != g->dma_bytes)
		return false;

	for (unsigned i = 0; i < pool->pinned; i++) {
		uint64_t pte;
		if (!i915_buffer_pte(pool, i, &pte) ||
		    pte != (pool->object->pages[i] | (2ULL << 52) | 1))
			return false;
		uint8_t *dst = (void *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[i]);
		if (i > pages) {
			/* Clear log, golden context, null capture and GuC private pages.
			 * The fixed ADS crosses multiple non-contiguous system pages. */
			memset(dst, 0, SHM_PAGE_SIZE);
			if (i >= first_ads && length) {
				size_t n = length < SHM_PAGE_SIZE ? length : SHM_PAGE_SIZE;
				memcpy(dst, ads, n);
				if (memcmp(dst, ads, n))
					return false;
				length -= n;
				ads += n;
			}
			continue;
		}
		size_t offset = i == pages ? g->dma_bytes : i * SHM_PAGE_SIZE;
		size_t n = bytes - offset;
		if (n > SHM_PAGE_SIZE)
			n = SHM_PAGE_SIZE;
		memcpy(dst, src + offset, n);
		if (n < SHM_PAGE_SIZE)
			memset(dst + n, 0, SHM_PAGE_SIZE - n);
		if (memcmp(dst, src + offset, n))
			return false;
	}
	return length == 0;
}

void
i915_guc_trial(const struct boot_info *boot, struct i915_snapshot *s)
{
	static struct i915_buffer pool;
	struct i915_guc_info *g = &s->guc;
	*g = (struct i915_guc_info){.status = "no module"};
	if (!boot || !boot->i915_guc)
		return;
	if (s->gt.estimated || s->gt.major != 12 || s->gt.release < 70 ||
	    s->gt.release > 74 || s->gt.uc_index != 9) {
		g->status = "unverified GT";
		return;
	}
	const struct limine_file *file = boot->i915_guc;
	const uint8_t *src = file->address;
	if (!i915_guc_parse(src, file->size, g))
		return;

	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned count = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	size_t length;
	const uint8_t *ads = i915_guc_ads_build(&s->gt, g->private_bytes, &length);
	if (!ads) {
		g->status = "ADS size or GT capabilities unavailable";
		return;
	}
	count += i915_guc_ads_pages(g->private_bytes);
	if (!i915_buffer_create(&pool, SHM_PAGE_SIZE, count + 1 + I915_GUC_LOG_PAGES)) {
		g->status = "firmware pin failed";
		return;
	}
	bool copied = stage_image(&pool, g, src, &s->gt, ads, length);
	if (!i915_buffer_release(&pool))
		g->status = "firmware release failed";
	else if (!copied)
		g->status = "firmware DMA staging failed";
	else {
		g->staged = true;
		g->status = "DMA setup verified in RAM, upload off";
	}
}
