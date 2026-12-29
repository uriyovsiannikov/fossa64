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
link_table(const struct i915_buffer *pool, unsigned parent, unsigned slot, unsigned child)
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

/* gen8_init_rsvd: dedicate a GPU-only page to the BCS0 workaround.
 * Use the final PTE of the batch PT, well clear of executable commands. */
static void
map_wa(const struct i915_buffer *pool, unsigned first, unsigned page)
{
	_Static_assert(I915_BLT_WA == I915_BLT_BATCH + (ENTRIES - 1) * SHM_PAGE_SIZE, "WA slot");
	table(pool, first + BATCH_PT)[ENTRIES - 1] =
	    gen12_pte_encode(pool->object->pages[page], MTL_PAT_UC, 0);
}

/* Only the offline layout uses this synthetic GGTT base. */
#define TRIAL_BASE 0x02000000U
static bool
stage_context(const struct i915_buffer *pool, unsigned first, unsigned root_page,
    uint32_t base, const struct i915_gt_info *gt)
{
	uint32_t *image[I915_LRC_PAGES];
	uint64_t ggtt[I915_LRC_PAGES];
	for (unsigned i = 0; i < I915_LRC_PAGES; i++) {
		if (!i915_buffer_pte(pool, first + i, &ggtt[i]) ||
		    ggtt[i] != (pool->object->pages[first + i] | (2ULL << 52) | 1))
			return false;
		image[i] = (uint32_t *)table(pool, first + i);
	}
	uint64_t root = pool->object->pages[root_page];
	if (!i915_lrc_build(gt, root, base, image, 1))
		return false;
	/* The boot trial owns this staging page until verification finishes. */
	static uint32_t h2g[4096 / sizeof(uint32_t)];
	uint32_t tail = 0;
	if (!i915_bcs_registration(h2g, 0, &tail, 2, 1, base) ||
	    tail != 13 || h2g[0] != 0x2000c || h2g[1] != 0x20004502 ||
	    h2g[11] != (base | 0x11d) || h2g[12])
		return false;
	const uint32_t *regs = image[I915_LRC_REGS], *ring = image[I915_LRC_RING];
	return (((uint64_t)regs[49] << 32) | regs[51]) == root &&
	    regs[9] == base + I915_LRC_RING * 4096 && regs[7] == 88 &&
	    ring[3] == base + I915_LRC_INDIRECT * 4096 + 4088 &&
	    ring[6] == I915_BLT_BATCH && !ring[7] &&
	    ring[9] == base + I915_LRC_INDIRECT * 4096 + 2048 &&
	    ring[17] == base + I915_LRC_STATUS * 4096 + 4 &&
	    ring[19] == 1 && !image[I915_LRC_STATUS][0];
}

const struct os_framebuffer_damage i915_bcs_damage[I915_BCS_STEPS] = {
	{0, 0, 64, 16}, {7, 2, 31, 9}, {25, 6, 39, 10}
};

/* The small resident copy test owns all dependencies in the same pinned
 * object as the GuC. Its PPGTT exposes the batch, two data pages and WA scratch. */
bool
i915_bcs_stage(const struct i915_buffer *pool, unsigned first, uint32_t lrc_base,
    const struct i915_gt_info *gt)
{
	enum { SRC_PT = DATA_PTS, DST_PT, SRC_PAGE, DST_PAGE };
	_Static_assert((int)SRC_PAGE == I915_BCS_SRC_PAGE && (int)DST_PAGE == I915_BCS_DST_PAGE, "private copy layout");
	if (!pool || !pool->object || pool->bound || pool->pinned != pool->object->page_count ||
	    first > pool->pinned || pool->pinned - first < I915_BCS_PAGES)
		return false;
	static struct i915_blt_batch batch;
	struct i915_blt_surface src = {I915_BLT_SRC, 1, 256, 64, 16};
	struct i915_blt_surface dst = {I915_BLT_DST, 1, 256, 64, 16};
	for (unsigned i = 0; i < I915_BCS_DATA_PAGES; i++)
		memset(table(pool, first + i), 0, SHM_PAGE_SIZE);
	link_table(pool, first + ROOT, 0, first + PDP);
	link_table(pool, first + PDP, 0, first + DIRECTORY);
	const unsigned pt[] = {BATCH_PT, SRC_PT, DST_PT};
	const unsigned page[] = {BATCH_PAGE, SRC_PAGE, DST_PAGE};
	const uint32_t va[] = {I915_BLT_BATCH, I915_BLT_SRC, I915_BLT_DST};
	for (unsigned i = 0; i < 3; i++) {
		link_table(pool, first + DIRECTORY, va[i] >> 21, first + pt[i]);
		table(pool, first + pt[i])[0] = gen12_pte_encode(
		    pool->object->pages[first + page[i]], MTL_PAT_UC, i == 2 ? 0 : PTE_READ_ONLY);
	}
	map_wa(pool, first, first + I915_BCS_WA_PAGE);
	_Static_assert(I915_BCS_STEPS * I915_BCS_BATCH_STRIDE <= SHM_PAGE_SIZE, "copy batches");
	uint8_t *commands = (void *)table(pool, first + BATCH_PAGE);
	if (!stage_context(pool, first + I915_BCS_DATA_PAGES, first, lrc_base, gt))
		return false;
	uint32_t *ring = (void *)table(pool, first + I915_BCS_DATA_PAGES + I915_LRC_RING);
	for (unsigned i = 0; i < I915_BCS_STEPS; i++) {
		if (!i915_blt_begin(&batch, gt, src, dst) ||
		    !i915_blt_copy(&batch, i915_bcs_damage[i]) || !i915_blt_end(&batch) ||
		    batch.used != 12 || batch.used * sizeof(uint32_t) > I915_BCS_BATCH_STRIDE ||
		    (i && !i915_lrc_copy_slot(ring, lrc_base, i, i + 1)))
			return false;
		memcpy(commands + i * I915_BCS_BATCH_STRIDE, batch.words, batch.used * sizeof(uint32_t));
	}
	uint32_t *pattern = (void *)table(pool, first + SRC_PAGE);
	for (unsigned i = 0; i < SHM_PAGE_SIZE / sizeof(*pattern); i++)
		pattern[i] = 0x7d510000U | i;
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
	unsigned scratch = count++;
	if (!i915_buffer_create(pool, 4096, count + I915_LRC_PAGES))
		return false;
	link_table(pool, ROOT, 0, PDP);
	link_table(pool, PDP, 0, DIRECTORY);
	link_table(pool, DIRECTORY, I915_BLT_BATCH >> 21, BATCH_PT);
	table(pool, BATCH_PT)[0] = gen12_pte_encode(pool->object->pages[BATCH_PAGE],
	    MTL_PAT_UC, PTE_READ_ONLY);
	map_wa(pool, 0, scratch);
	if (!map_data(pool, DATA_PTS, I915_BLT_SRC, &pair[0], true) ||
	    !map_data(pool, dst_pt, I915_BLT_DST, &pair[1], false) ||
	    !stage_context(pool, count, ROOT, TRIAL_BASE, &batch->gt)) {
		(void)i915_buffer_release(pool);
		return false;
	}
	memcpy(table(pool, BATCH_PAGE), batch->words, batch->used * sizeof(uint32_t));
	return true;
}

/* The boot-time RAM trial owns the pair exclusively. Check the directory
 * links before looking at leaf pages, always through known pool indices. */
static bool
verify_data(const struct i915_buffer *pool, const struct i915_buffer *data,
    unsigned first, uint32_t base, bool writable)
{
	unsigned dir = base >> 21;
	if (table(pool, DIRECTORY)[dir - 1])
		return false;
	for (unsigned j = 0; j < data->pinned; j++) {
		unsigned pt = first + j / ENTRIES;
		if (!(j % ENTRIES) && table(pool, DIRECTORY)[dir + j / ENTRIES] !=
		    (pool->object->pages[pt] | 0x1bULL))
			return false;
		if (table(pool, pt)[j % ENTRIES] !=
		    (data->object->pages[j] | (writable ? 0x13ULL : 0x11ULL)))
			return false;
	}
	unsigned tail = data->pinned % ENTRIES;
	if (tail && table(pool, first + data->pinned / ENTRIES)[tail])
		return false;
	return !table(pool, DIRECTORY)[dir + (data->pinned + ENTRIES - 1) / ENTRIES];
}

/* One immutable address space per context. Both scanout targets have distinct
 * addresses, so alternating planes never requires changing a live PTE. */
bool
i915_present_map(struct i915_buffer *pool, const struct i915_buffer *src,
    const struct i915_buffer *dst)
{
	const struct i915_buffer *buffers[] = {src, &dst[0], &dst[1]};
	const uint32_t va[] = {I915_BLT_SRC, I915_BLT_DST, I915_BLT_DST2};
	unsigned count = DATA_PTS;
	for (unsigned i = 0; i < 3; i++) {
		const struct i915_buffer *b = buffers[i];
		if ((i && b->imported) || !b->object || !b->pinned || b->pinned > 8192 ||
		    b->pinned != b->object->page_count || b->pitch != src->pitch ||
		    b->height != src->height || b->pinned != src->pinned)
			return false;
		for (unsigned j = 0; j < i; j++)
			if (b->object == buffers[j]->object)
				return false;
		count += (b->pinned + ENTRIES - 1) / ENTRIES;
	}
	if (!i915_buffer_create(pool, SHM_PAGE_SIZE, count + 1))
		return false;
	link_table(pool, ROOT, 0, PDP);
	link_table(pool, PDP, 0, DIRECTORY);
	link_table(pool, DIRECTORY, I915_BLT_BATCH >> 21, BATCH_PT);
	table(pool, BATCH_PT)[0] = gen12_pte_encode(pool->object->pages[BATCH_PAGE],
	    MTL_PAT_UC, PTE_READ_ONLY);
	map_wa(pool, 0, count);
	unsigned pt = DATA_PTS;
	for (unsigned i = 0; i < 3; i++) {
		if (!map_data(pool, pt, va[i], buffers[i], !i) ||
		    !verify_data(pool, buffers[i], pt, va[i], i != 0))
			goto fail;
		pt += (buffers[i]->pinned + ENTRIES - 1) / ENTRIES;
	}
	if (i915_buffer_flush(pool))
		return true;
fail:
	(void)i915_buffer_release(pool);
	return false;
}

bool
i915_present_batch(struct i915_buffer *pool, const struct i915_blt_batch *batch)
{
	if (!pool->object || pool->pinned <= BATCH_PAGE || !batch->sealed ||
	    !batch->ready || !batch->used || batch->used > 1024)
		return false;
	uint8_t *page = (void *)table(pool, BATCH_PAGE);
	size_t bytes = batch->used * sizeof(uint32_t);
	memcpy(page, batch->words, bytes);
	for (size_t i = 0; i < bytes; i += 64)
		__asm__ volatile ("clflush (%0)" :: "r"(page + i) : "memory");
	__asm__ volatile ("mfence" ::: "memory");
	return true;
}

const char *
i915_blt_trial(const struct i915_snapshot *s, const struct i915_buffer *pair)
{
	static struct i915_blt_batch batch;
	static struct i915_buffer pool;
	struct i915_blt_surface src = {I915_BLT_SRC, pair[0].pinned, s->pitch, s->width, s->height};
	struct i915_blt_surface dst = {I915_BLT_DST, pair[1].pinned, s->pitch, s->width, s->height};
	struct os_framebuffer_present frame = {
		.pitch = src.pitch, .count = 1, .damage = {{0, 0, s->width, s->height}}
	};
	if (!i915_blt_begin(&batch, &s->gt, src, dst))
		return "skipped (unverified GT or unsupported surface)";
	if (!i915_blt_clear(&batch, 0) || !i915_blt_present(&batch, &frame, NULL) || !i915_blt_end(&batch))
		return "batch construction failed";
	if (!i915_blt_stage(&pool, pair, &batch))
		return "PPGTT or BCS0 context staging failed";
	const uint64_t *pages = pool.object->pages;
	bool ok = table(&pool, ROOT)[0] == (pages[PDP] | 0x1bULL) &&
	    table(&pool, PDP)[0] == (pages[DIRECTORY] | 0x1bULL) &&
	    table(&pool, DIRECTORY)[I915_BLT_BATCH >> 21] == (pages[BATCH_PT] | 0x1bULL) &&
	    table(&pool, BATCH_PT)[0] == (pages[BATCH_PAGE] | 0x11ULL) &&
	    !table(&pool, BATCH_PT)[1] && batch.used == 28 &&
	    !memcmp(table(&pool, BATCH_PAGE), batch.words, batch.used * sizeof(uint32_t)) &&
	    verify_data(&pool, &pair[0], DATA_PTS, I915_BLT_SRC, false) &&
	    verify_data(&pool, &pair[1], DATA_PTS + (src.pages + ENTRIES - 1) / ENTRIES,
	        I915_BLT_DST, true);
	if (!i915_buffer_release(&pool))
		return "BCS0 pool release failed";
	return ok ? "batch, PPGTT and BCS0 ring verified in RAM, GuC registration encoded" : "PPGTT verification failed";
}
