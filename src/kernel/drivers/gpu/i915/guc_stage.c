// SPDX-License-Identifier: BSD-2-Clause
/* Boot-time RAM trial only. No GT register access or DMA. */
#include <string.h>
#include "kernel/boot.h"
#include "kernel/vmm.h"
#include "guc.h"
#include "scanout.h"

/* Two disjoint GGTT ranges in the RAM model. The primary firmware
 * window starts above the GuC address limit. Its signature needs a
 * second, GuC-visible mapping, with no adjacent firmware bytes. */
#define FW_BASE 0xfee00000U
#define RSA_BASE 0x10000000U

static bool
stage_image(const struct i915_buffer *pool, const struct i915_guc_info *g,
    const uint8_t *src)
{
	struct i915_guc_dma dma;
	if (!i915_guc_dma_build(&dma, g, FW_BASE, RSA_BASE))
		return false;
	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned pages = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	if (pool->pinned != pages + 1 || dma.writes[0].value != RSA_BASE ||
	    dma.writes[1].value != FW_BASE || dma.writes[2].value ||
	    dma.writes[5].value != g->dma_bytes)
		return false;

	for (unsigned i = 0; i <= pages; i++) {
		uint64_t pte;
		if (!i915_buffer_pte(pool, i, &pte) ||
		    pte != (pool->object->pages[i] | (2ULL << 52) | 1))
			return false;
		uint8_t *dst = (void *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[i]);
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
	return true;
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
	if (!i915_buffer_create(&pool, SHM_PAGE_SIZE, count + 1)) {
		g->status = "firmware pin failed";
		return;
	}
	bool copied = stage_image(&pool, g, src);
	if (!i915_buffer_release(&pool))
		g->status = "firmware release failed";
	else if (!copied)
		g->status = "firmware DMA staging failed";
	else {
		g->staged = true;
		g->status = "DMA setup verified in RAM, upload off";
	}
}
