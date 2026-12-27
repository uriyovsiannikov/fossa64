// SPDX-License-Identifier: BSD-2-Clause
/* Private four-level PPGTT for the offline BCS0 migration trial. All
 * mappings are in the first GiB and use 4 KiB system memory pages. */
#include <string.h>
#include "blt.h"
#include "scanout.h"
#include "kernel/vmm.h"
#include <linux/bits.h>

typedef u64 dma_addr_t;
enum i915_cache_level { I915_CACHE_NONE };
#define _PAGE_PWT BIT_ULL(3)
#define _PAGE_PCD BIT_ULL(4)
#define unlikely(x) __builtin_expect(!!(x), 0)
#include "upstream/drivers/gpu/drm/i915/gt/intel_gtt.h.inc"
#include "upstream/drivers/gpu/drm/i915/gt/gen8_ppgtt.c.inc"

enum { ROOT, PDP, DIRECTORY, BATCH_PT, BATCH_PAGE, DATA_PTS };
enum { ENTRIES = 512, MTL_PAT_UC = 2 };

static uint64_t *
table(const struct i915_buffer *pool, unsigned index)
{
	return (uint64_t *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[index]);
}

static void
link_table(struct i915_buffer *pool, unsigned parent, unsigned slot, unsigned child)
{
	table(pool, parent)[slot] = gen8_pde_encode(pool->object->pages[child], I915_CACHE_NONE);
}

static bool
map_data(struct i915_buffer *pool, unsigned first, uint32_t base,
    const struct i915_buffer *buffer, bool readonly)
{
	for (unsigned i = 0; i < buffer->pinned; i++) {
		unsigned pt = first + i / ENTRIES;
		uint64_t page = buffer->object->pages[i];
		if ((page & 4095) || page >= (1ULL << 46))
			return false;
		if (!(i % ENTRIES))
			link_table(pool, DIRECTORY, (base >> 21) + i / ENTRIES, pt);
		table(pool, pt)[i % ENTRIES] = gen12_pte_encode(page, MTL_PAT_UC,
		    readonly ? PTE_READ_ONLY : 0);
	}
	return true;
}

/* Source and destination remain pinned by the caller until pool release.
 * This staging path never installs the root into a hardware context. */
bool
i915_blt_stage(struct i915_buffer *pool, const struct i915_buffer *pair,
    const struct i915_blt_batch *batch)
{
	if (!pool || pool->object || !pair || !batch || !batch->sealed || !batch->ready ||
	    batch->used < 2 || batch->used > 1024 || pair[0].object == pair[1].object ||
	    batch->src.address != I915_BLT_SRC || batch->dst.address != I915_BLT_DST)
		return false;
	for (unsigned i = 0; i < 2; i++) {
		const struct i915_blt_surface *s = i ? &batch->dst : &batch->src;
		if (!pair[i].object || !pair[i].pinned || pair[i].pinned > 8192 ||
		    pair[i].pinned != pair[i].object->page_count || s->pages != pair[i].pinned ||
		    s->pitch != pair[i].pitch || s->height != pair[i].height)
			return false;
	}
	unsigned dst_pt = DATA_PTS + (pair[0].pinned + ENTRIES - 1) / ENTRIES;
	unsigned count = dst_pt + (pair[1].pinned + ENTRIES - 1) / ENTRIES;
	if (!i915_buffer_create(pool, 4096, count))
		return false;
	link_table(pool, ROOT, 0, PDP);
	link_table(pool, PDP, 0, DIRECTORY);
	link_table(pool, DIRECTORY, I915_BLT_BATCH >> 21, BATCH_PT);
	table(pool, BATCH_PT)[0] = gen12_pte_encode(pool->object->pages[BATCH_PAGE],
	    MTL_PAT_UC, PTE_READ_ONLY);
	if (!map_data(pool, DATA_PTS, I915_BLT_SRC, &pair[0], true) ||
	    !map_data(pool, dst_pt, I915_BLT_DST, &pair[1], false)) {
		(void)i915_buffer_release(pool);
		return false;
	}
	memcpy(table(pool, BATCH_PAGE), batch->words, batch->used * sizeof(uint32_t));
	return true;
}
