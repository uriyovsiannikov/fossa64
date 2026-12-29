// SPDX-License-Identifier: BSD-2-Clause
/* Use the kernel's shm_object implementation with non-contiguous test RAM. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "abi/drm.h"
#include "kernel/drm.h"
#include "kernel/framebuffer_device.h"
#include "kernel/errno.h"
#include "kernel/i915.h"
#include "kernel/vfs.h"
#include "kernel/dma.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/pmm.h"
#include "kernel/vmm.h"
#include "scanout.h"
#include "blt.h"
#include "display.h"
#include "test_edid.h"
#include <drm/drm_rect.h>
#include <drm/drm_mode.h>

#define PAGE_COUNT 16384U
static _Alignas(4096) uint8_t ram[PAGE_COUNT][4096];
static bool allocated[PAGE_COUNT], pinned[PAGE_COUNT];
static size_t allocs, pins, next, objects;
static bool identity = true;
static size_t alloc_limit = PAGE_COUNT, pin_limit = PAGE_COUNT;

uint64_t vmm_hhdm_offset(void) { return (uintptr_t)ram; }
bool dma_identity_addressing_available(void) { return identity; }
void klog(const char *msg) { (void)msg; abort(); }
_Noreturn void kernel_halt(void) { abort(); }
void *kheap_alloc(size_t bytes)
{
	void *p = malloc(bytes);
	assert(p);
	objects++;
	return p;
}
bool kheap_free(void *ptr)
{
	assert(ptr && objects);
	objects--;
	free(ptr);
	return true;
}
bool pmm_alloc_page(uint64_t *page)
{
	if (allocs >= alloc_limit)
		return false;
	while (allocated[next])
		next = (next + 3) % PAGE_COUNT;
	*page = next * SHM_PAGE_SIZE;
	allocated[next] = true;
	memset(ram[next], 0xcc, sizeof(ram[next]));
	next = (next + 3) % PAGE_COUNT;
	allocs++;
	return true;
}
bool pmm_free_page(uint64_t page)
{
	size_t i = page / SHM_PAGE_SIZE;
	assert(i < PAGE_COUNT && allocated[i] && !pinned[i] && allocs);
	allocated[i] = false;
	allocs--;
	return true;
}
bool pmm_dma_pin_contiguous(uint64_t page, size_t count)
{
	size_t i = page / SHM_PAGE_SIZE;
	assert(count == 1 && i < PAGE_COUNT && allocated[i] && !pinned[i]);
	if (pins >= pin_limit)
		return false;
	pinned[i] = true;
	pins++;
	return true;
}
bool pmm_dma_unpin_contiguous(uint64_t page, size_t count)
{
	size_t i = page / SHM_PAGE_SIZE;
	assert(count == 1 && i < PAGE_COUNT && allocated[i] && pinned[i] && pins);
	pinned[i] = false;
	pins--;
	return true;
}

static void test_alloc(void)
{
	struct i915_buffer a = {0}, b = {0};
	uint64_t pte;
	identity = false;
	assert(!i915_buffer_create(&a, 12544, 2080));
	identity = true;
	assert(!i915_buffer_create(&a, 0, 1));
	assert(!i915_buffer_create(&a, 12545, 2080));
	assert(!i915_buffer_create(&a, 32768, UINT32_MAX));
	alloc_limit = 5;
	assert(!i915_buffer_create(&a, 4096, 6));
	assert(!allocs && !pins && !objects);
	alloc_limit = PAGE_COUNT;
	for (pin_limit = 0; pin_limit < 6; pin_limit++) {
		assert(!i915_buffer_create(&a, 4096, 6));
		assert(!allocs && !pins && !objects);
		assert(!i915_buffer_pte(&a, 0, &pte));
	}
	pin_limit = PAGE_COUNT;
	struct shm_object *source;
	assert(shm_object_create(6, &source));
	assert(!i915_source_pin(&a, source, 4096, 5));
	pin_limit = 3;
	assert(!i915_source_pin(&a, source, 4096, 6));
	assert(!pins && source->references == 1 && !a.object);
	pin_limit = PAGE_COUNT;
	assert(i915_source_pin(&a, source, 4096, 6));
	assert(pins == 6 && source->references == 2 && !i915_buffer_pte(&a, 0, &pte));
	assert(shm_object_release(source) && i915_buffer_release(&a));
	assert(!allocs && !pins && !objects);
	assert(i915_buffer_create(&a, 12544, 2080));
	assert(!i915_buffer_create(&a, 12544, 2080));
	assert(i915_buffer_create(&b, 12544, 2080));
	assert(a.pinned == (12544U * 2080 + 4095) / 4096);
	assert(pins == 2 * a.pinned && pins == allocs && objects == 2);
	for (size_t i = 0; i < a.pinned; i++) {
		assert(i915_buffer_pte(&a, i, &pte));
		assert(pte == (a.object->pages[i] | (2ULL << 52) | 1));
		assert(!ram[a.object->pages[i] / 4096][4095]);
	}
	assert(!i915_buffer_pte(&a, a.pinned, &pte));
	a.bound = true;
	assert(!i915_buffer_release(&a) && pins == allocs);
	a.bound = false;
	assert(i915_buffer_release(&a) && i915_buffer_release(&b));
	assert(i915_buffer_create(&a, 64, 65) && a.pinned == 2);
	assert(i915_buffer_release(&a));
	assert(!allocs && !pins && !objects);
}

static uint32_t *pixel(struct shm_object *object, size_t pitch, unsigned x, unsigned y)
{
	size_t offset = pitch * y + x * 4;
	return (uint32_t *)((uintptr_t)ram + object->pages[offset / 4096] + offset % 4096);
}

static void test_damage(void)
{
	enum { WIDTH = 1031, HEIGHT = 12, PITCH = 4160 };
	struct i915_buffer buffers[2] = {0};
	struct shm_object *src;
	assert(shm_object_create(13, &src));
	for (unsigned i = 0; i < 2; i++)
		assert(i915_buffer_create(&buffers[i], PITCH, HEIGHT));
	struct os_framebuffer_present prev = {0};
	for (unsigned frame = 0; frame < 12; frame++) {
		struct os_framebuffer_present req = {.pitch = WIDTH * 4, .count = 2,
		    .damage = {{1001, frame, 30, 1}, {frame, 0, 3, HEIGHT}}};
		for (unsigned y = 0; y < HEIGHT; y++)
			for (unsigned x = 0; x < WIDTH; x++)
				if (!frame || (y == frame && x >= 1001) || (x >= frame && x < frame + 3))
					*pixel(src, req.pitch, x, y) = (frame + 1) * 20000 + y * WIDTH + x;
		struct i915_buffer *dst = &buffers[frame % 2];
		assert(i915_buffer_upload(dst, WIDTH, src, &req, frame < 2 ? NULL : &prev));
		for (unsigned y = 0; y < HEIGHT; y++)
			for (unsigned x = 0; x < PITCH / 4; x++)
				assert(*pixel(dst->object, PITCH, x, y) ==
				    (x < WIDTH ? *pixel(src, req.pitch, x, y) : 0));
		prev = req;
	}
	/* Bridge, overlap and containment, with an untouched gap at x=7. */
	struct os_framebuffer_present partial = {.pitch = WIDTH * 4, .count = 6,
	    .damage = {{0, 0, 2, 1}, {4, 0, 2, 1}, {2, 0, 2, 1},
	    {5, 0, 2, 1}, {1, 0, 1, 1}, {8, 0, 1, 1}}};
	for (unsigned x = 0; x < 9; x++)
		*pixel(src, partial.pitch, x, 0) = 0xabcd;
	uint32_t gap = *pixel(buffers->object, PITCH, 7, 0);
	assert(i915_stage_upload(buffers, WIDTH, src, &partial, false) == 32);
	for (unsigned x = 0; x < 9; x++)
		assert(*pixel(buffers->object, PITCH, x, 0) == (x == 7 ? gap : 0xabcd));
	partial.damage[5].width = UINT32_MAX;
	assert(!i915_stage_upload(buffers, WIDTH, src, &partial, false));
	/* A solid block crosses SHM pages. Replay it with a changed last
	 * pixel to a second target after skipping the initial CPU upload. */
	struct i915_gt_info gt = {.major = 12, .release = 74, .uc_index = 9};
	struct i915_blt_surface from = {I915_BLT_SRC, 13, PITCH, WIDTH, HEIGHT}, to = from;
	to.address = I915_BLT_DST;
	struct i915_blt_batch batch;
	struct i915_flip_stats stats = {0};
	struct os_framebuffer_present block = {.pitch = WIDTH * 4, .count = 1,
	    .damage = {{900, 0, 131, 3}}};
	struct os_framebuffer_present dot = {.pitch = WIDTH * 4, .count = 1,
	    .damage = {{0, 5, 1, 1}}};
	for (unsigned y = 0; y < 3; y++)
		for (unsigned x = 900; x < WIDTH; x++)
			*pixel(src, block.pitch, x, y) = 0x11223344;
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_frame(&batch, buffers, src, &dot, &block, false, &stats));
	assert(batch.used == 26 && batch.words[0] == 0x5110000e && batch.words[7] == 0x11223344);
	assert(batch.words[16] == 0x50800008 && stats.upload_bytes == 4 && stats.fill_pixels == 393);
	*pixel(src, block.pitch, WIDTH - 1, 2) = 0xdeadbeef;
	dot.damage[0] = (struct os_framebuffer_damage){WIDTH - 1, 2, 1, 1};
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_frame(&batch, buffers, src, &dot, &block, false, &stats));
	assert(batch.used == 10 && batch.words[0] == 0x50800008 && stats.upload_bytes == 394 * 4);
	assert(*pixel(buffers->object, PITCH, 900, 0) == 0x11223344);
	assert(*pixel(buffers->object, PITCH, WIDTH - 1, 2) == 0xdeadbeef);
	/* The solid strip deliberately disagrees with SHM. Only the rest
	 * may be uploaded, even when both spans share a source page. */
	struct os_drm_compose plan = {.fills = 1, .count = 2, .color = 0xff012345,
	    .boxes = {{900, 0, WIDTH, HEIGHT}, {0, 0, 900, HEIGHT}}};
	assert(i915_partition_valid(&plan, WIDTH, HEIGHT));
	plan.boxes[1].x2++;
	assert(!i915_partition_valid(&plan, WIDTH, HEIGHT));
	plan.boxes[1].x2 -= 2;
	assert(!i915_partition_valid(&plan, WIDTH, HEIGHT));
	plan.boxes[1].x2++;
	stats = (struct i915_flip_stats){0};
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, buffers, src, &dot, NULL, &plan, &stats));
	assert(batch.used == 26 && batch.words[7] == plan.color && batch.words[2] == 900);
	assert(batch.words[19] == (HEIGHT << 16 | 900));
	assert(stats.direct_fills == 1 && stats.upload_bytes == 900 * HEIGHT * 4);
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, buffers, src, &dot, &block, &plan, &stats));
	assert(batch.used == 16 && batch.words[3] == (3U << 16 | WIDTH));
	assert(stats.direct_fills == 2 && stats.upload_bytes == 900 * HEIGHT * 4);
	/* An imported source may feed copy rectangles, never the fill strip.
	 * The source pitch must match the immutable read-only mapping. */
	struct i915_buffer input = {0};
	struct i915_flip_stats direct = {0};
	assert(i915_source_pin(&input, src, PITCH, HEIGHT));
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(!i915_stage_partition(&batch, &input, src, &dot, NULL, &plan, &direct));
	struct os_framebuffer_present aligned = dot;
	aligned.pitch = PITCH;
	assert(i915_stage_partition(&batch, &input, src, &aligned, NULL, &plan, &direct));
	assert(batch.used == 26 && direct.direct_fills == 1 && !direct.upload_bytes);
	assert(direct.direct_bytes == 900 * HEIGHT * 4);
	struct os_drm_compose move = {.moves = 1, .count = 2, .dx = -10,
	    .boxes = {{0, 0, 900, HEIGHT}, {900, 0, WIDTH, HEIGHT}}};
	assert(i915_partition_valid(&move, WIDTH, HEIGHT));
	move.dx = 1;
	assert(!i915_partition_valid(&move, WIDTH, HEIGHT));
	move.dx = INT16_MIN;
	assert(!i915_partition_valid(&move, WIDTH, HEIGHT));
	move.dx = -10;
	move.moves = UINT32_MAX;
	assert(!i915_partition_valid(&move, WIDTH, HEIGHT));
	move.moves = 1;
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, &input, src, &aligned, NULL, &move, &direct));
	assert(!direct.move_pixels && batch.words[8] == I915_BLT_SRC);
	aligned.damage[0] = (struct os_framebuffer_damage){899, 2, 4, 3};
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, &input, src, &aligned, &aligned, &move, &direct));
	assert(direct.move_pixels == 3 && batch.used == 20);
	assert(batch.words[6] == (2U << 16 | 909) && batch.words[8] == I915_BLT_DST2);
	assert(batch.words[18] == I915_BLT_SRC);
	assert(!i915_blt_move(&batch, aligned.damage[0], 0, 3) && batch.used == 20);
	assert(i915_buffer_release(&input));
	/* 64 little disjoint spans, each crossing only the copy box. */
	struct os_framebuffer_present sparse = {.pitch = WIDTH * 4, .count = OS_FB_MAX_DAMAGE};
	for (unsigned i = 0; i < sparse.count; i++)
		sparse.damage[i] = (struct os_framebuffer_damage){2 * i, 0, 1, 1};
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, buffers, src, &sparse, &sparse, &plan, &stats));
	assert(batch.used == 640 && stats.direct_fills == 2);
	struct os_framebuffer_present other = sparse;
	for (unsigned i = 0; i < other.count; i++)
		other.damage[i].y = 3;
	assert(i915_blt_begin(&batch, &gt, from, to));
	assert(i915_stage_partition(&batch, buffers, src, &other, &sparse, &plan, &stats));
	assert(batch.used == 26 && stats.direct_fills == 3);
	struct os_framebuffer_present invalid = prev;
	invalid.damage[1].height++;
	assert(!i915_buffer_upload(buffers, WIDTH, src, &invalid, NULL));
	assert(!i915_buffer_upload(buffers, WIDTH, src, &prev, &invalid));
	invalid = prev;
	invalid.pitch = 8192;
	assert(!i915_buffer_upload(buffers, WIDTH, src, &invalid, NULL));
	assert(!i915_buffer_upload(buffers, WIDTH, buffers[0].object, &prev, NULL));
	assert(shm_object_release(src));
	assert(i915_buffer_release(&buffers[0]) && i915_buffer_release(&buffers[1]));
	assert(!allocs && !pins && !objects);
}

/* Plane shadow register and live register latch independently. */
static uint32_t regs[1024];
static bool stalled, missed;
uint64_t timer_tsc_frequency(void) { return 1000000000; }
uint64_t timer_monotonic_ns(void)
{
	static uint64_t time;
	time += 1000000;
	if (!stalled && time % 8000000 == 0) {
		regs[0x40 / 4]++;
		regs[0xac / 4] = regs[0x84 / 4];
		if (!missed)
			regs[0x1ac / 4] = regs[0x19c / 4];
	}
	return time;
}

static uint64_t *pending_pte;
static unsigned finishes;

static bool finish_copy(void)
{
	assert(pending_pte && !finishes);
	*pending_pte ^= 1;
	finishes++;
	return true;
}

static bool stalled_copy(unsigned target, const struct shm_object *source,
    const struct os_framebuffer_present *update, const struct os_framebuffer_present *previous)
{
	assert(target == 1 && source && update && !previous);
	return false;
}

static bool changed_copy(unsigned target, const struct shm_object *source,
    const struct os_framebuffer_present *update, const struct os_framebuffer_present *previous)
{
	assert(!target && source && update && !previous);
	*pending_pte ^= 1;
	return true;
}

static void test_flip(void)
{
	enum { W = 128, H = 16, PITCH = W * 4 };
	uint64_t entries[2][4] = {0};
	struct i915_flip f = {
		.pipe = regs + 2, .boot = 0x200000, .width = W,
		.surface = {0x10001000, 0x10201000},
		.windows = {{entries[0], 4, 0, NULL}, {entries[1], 4, 0, NULL}}
	};
	struct shm_object *src;
	assert(shm_object_create(2, &src));
	for (unsigned i = 0; i < 2; i++)
		assert(i915_buffer_create(&f.buffers[i], PITCH, H));
	assert(i915_bind_pair(f.buffers, f.windows));
	regs[2] = 0xc0000000;
	regs[0x40 / 4] = UINT32_MAX;
	regs[0x180 / 4] = 0x84000200;
	regs[0x188 / 4] = PITCH / 64;
	regs[0x190 / 4] = ((H - 1) << 16) | (W - 1);
	regs[0x19c / 4] = regs[0x1ac / 4] = f.boot;
	assert(!i915_flip_prepare(&f)); /* async */
	regs[0x180 / 4] = 0x84000000;
	assert(i915_flip_prepare(&f));
	/* Between programming SURF and observing SURFLIVE the IRQ may
	 * see either end of this flip, but never a third address. */
	uint32_t seq;
	assert(i915_flip_irq_sequence(&f, &seq) && seq == UINT32_MAX);
	regs[0x19c / 4] = f.surface[0];
	assert(!i915_flip_irq_sequence(&f, &seq));
	f.irq_surfaces = (uint64_t)f.surface[0] << 32 | f.boot;
	assert(i915_flip_irq_sequence(&f, &seq));
	regs[0x1ac / 4] = f.surface[0];
	assert(i915_flip_irq_sequence(&f, &seq));
	regs[0x1ac / 4] = f.surface[1];
	assert(!i915_flip_irq_sequence(&f, &seq));
	regs[0x19c / 4] = regs[0x1ac / 4] = 0x400000;
	assert(!i915_flip_irq_sequence(&f, &seq));
	regs[0x19c / 4] = regs[0x1ac / 4] = f.boot;
	assert(i915_flip_prepare(&f));
	struct os_framebuffer_present req = {.pitch = PITCH, .count = 1,
	    .damage = {{0, 0, 1, 1}}};
	for (unsigned i = 0; i < 6; i++) {
		req.damage[0].x = i;
		*pixel(src, PITCH, i, 0) = i + 1;
		assert(i915_flip_show(&f, 1, src, &req));
		assert(f.front == i % 2 && regs[0x1ac / 4] == f.surface[i % 2]);
		for (unsigned j = 0; j <= i; j++)
			assert(*pixel(f.buffers[f.front].object, PITCH, j, 0) == j + 1);
	}
	*pixel(src, PITCH, 101, 2) = 77;
	assert(i915_flip_show(&f, 2, src, &req));
	assert(*pixel(f.buffers[f.front].object, PITCH, 101, 2) == 77);
	f.copy = stalled_copy;
	f.finish = finish_copy;
	*pixel(f.buffers[1].object, PITCH, 101, 2) = 123;
	assert(!i915_flip_show(&f, 2, src, &req));
	assert(f.failed && i915_flip_at_boot(&f) && regs[0x1ac / 4] == f.boot);
	assert(*pixel(f.buffers[1].object, PITCH, 101, 2) == 123);
	assert(!finishes);
	/* A transient mismatch must be caught between submit and finish.
	 * Drain once, even though the target can no longer be armed. */
	f.failed = false;
	assert(i915_flip_prepare(&f));
	pending_pte = &entries[0][1];
	f.copy = changed_copy;
	assert(!i915_flip_show(&f, 2, src, &req));
	assert(finishes == 1 && f.failed && i915_flip_at_boot(&f));
	f.copy = NULL;
	f.finish = NULL;
	f.failed = false;
	assert(i915_flip_prepare(&f));
	entries[0][1] ^= 1;
	assert(!i915_flip_show(&f, 2, src, &req) && f.failed && !f.armed);
	entries[0][1] ^= 1;
	f.failed = false;
	assert(i915_flip_prepare(&f));
	missed = true;
	assert(!i915_flip_show(&f, 2, src, &req) && f.failed && !f.armed);
	assert(regs[0x19c / 4] == f.boot);
	missed = false;
	f.failed = false;
	assert(i915_flip_prepare(&f) && i915_flip_show(&f, 2, src, &req));
	stalled = true;
	assert(!i915_flip_show(&f, 2, src, &req) && f.failed && f.armed);
	assert(!i915_buffer_release(&f.buffers[0]));
	stalled = false;
	regs[0x19c / 4] = 0x400000;
	assert(!i915_flip_restore(&f) && regs[0x19c / 4] == 0x400000);
	regs[0x19c / 4] = f.surface[0];
	regs[0x188 / 4]++;
	assert(!i915_flip_restore(&f) && regs[0x19c / 4] == f.surface[0]);
	regs[0x188 / 4]--;
	assert(i915_flip_restore(&f) && i915_flip_at_boot(&f));
	assert(i915_unbind_pair(f.buffers, f.windows));
	for (unsigned i = 0; i < 2; i++)
		assert(i915_buffer_release(&f.buffers[i]));
	assert(shm_object_release(src) && !allocs && !pins && !objects);
}

/* Independent four-level walker. Reject any pointer outside the pinned
 * test RAM before translating it to a host pointer. */
static uint64_t walk(const struct i915_buffer *pool, uint32_t address)
{
	uint64_t page = pool->object->pages[0];
	for (unsigned level = 4; level; level--) {
		assert(!(page & 4095) && page / 4096 < PAGE_COUNT && pinned[page / 4096]);
		unsigned slot = ((uint64_t)address >> (12 + 9 * (level - 1))) & 511;
		uint64_t entry;
		memcpy(&entry, &ram[page / 4096][slot * 8], sizeof(entry));
		if (!entry || level == 1)
			return entry;
		assert((entry & 4095) == 0x1b);
		page = entry & ~4095ULL;
	}
	abort();
}

static void test_ppgtt(void)
{
	struct i915_buffer pair[2] = {0}, pool = {0};
	struct i915_blt_batch batch;
	struct i915_gt_info gt = {.major = 12, .release = 71, .uc_index = 9};
	struct i915_blt_surface src = {I915_BLT_SRC, 6338, 12480, 3120, 2080};
	struct i915_blt_surface dst = {I915_BLT_DST, 6370, 12544, 3120, 2080};
	assert(i915_buffer_create(&pool, 4096, I915_BCS_PAGES));
	assert(!i915_bcs_stage(&pool, 1, 0x12009000, &gt));
	assert(i915_bcs_stage(&pool, 0, 0x12009000, &gt));
	assert(walk(&pool, I915_BLT_BATCH) == (pool.object->pages[4] | 0x11));
	assert(walk(&pool, I915_BLT_SRC) == (pool.object->pages[7] | 0x11));
	assert(walk(&pool, I915_BLT_DST) == (pool.object->pages[8] | 0x13));
	assert(!walk(&pool, I915_BLT_DST + 4096) && !walk(&pool, 0x12009000));
	assert(walk(&pool, 0x3ff000) == (pool.object->pages[9] | 0x13));
	assert(!walk(&pool, 0x3fe000) && !walk(&pool, 0x400000));
	const uint32_t *slots = (void *)ram[pool.object->pages[14] / 4096];
	const uint32_t *commands = (void *)ram[pool.object->pages[4] / 4096];
	const unsigned xy[] = {0, 0x20007, 0x60019}, end[] = {0x100040, 0xb0026, 0x100040};
	for (unsigned i = 0; i < 3; i++) {
		assert(slots[24*i + 6] == 0x200000 + 64*i && slots[24*i + 19] == i + 1);
		assert(commands[16*i + 2] == xy[i] && commands[16*i + 3] == end[i]);
		assert(commands[16*i + 6] == xy[i] && commands[16*i + 10] == 0x5000000);
	}
	const uint32_t *source = (void *)ram[pool.object->pages[7] / 4096];
	const uint32_t *dest = (void *)ram[pool.object->pages[8] / 4096];
	for (unsigned i = 0; i < 1024; i++)
		assert(source[i] == (0x7d510000U | i) && !dest[i]);
	assert(i915_buffer_release(&pool));
	struct os_framebuffer_present now = {.base = UINT64_MAX, .pitch = src.pitch,
	    .count = 1, .damage = {{10, 4, 20, 8}}};
	struct os_framebuffer_present old = {.pitch = dst.pitch, .count = 2,
	    .damage = {{15, 5, 2, 2}, {100, 30, 8, 4}}};
	assert(i915_blt_begin(&batch, &gt, src, dst));
	assert(i915_blt_present(&batch, &now, &old) && batch.used == 20);
	assert(batch.words[2] == (30U << 16 | 100) && batch.words[12] == (4U << 16 | 10));
	assert(batch.words[4] == dst.address && batch.words[8] == src.address);
	assert(batch.words[7] == src.pitch && batch.words[1] == (0x3000000 | dst.pitch));
	now.pitch += 4;
	assert(!i915_blt_present(&batch, &now, &old) && batch.used == 20);
	now.pitch = src.pitch;
	old.damage[1].width = UINT32_MAX;
	assert(!i915_blt_present(&batch, &now, &old) && batch.used == 20);
	now.count = old.count = OS_FB_MAX_DAMAGE;
	for (unsigned i = 0; i < now.count; i++) {
		now.damage[i] = (struct os_framebuffer_damage){i, 1, 1, 1};
		old.damage[i] = (struct os_framebuffer_damage){i, 2, 1, 1};
	}
	assert(i915_blt_begin(&batch, &gt, src, dst));
	assert(i915_blt_present(&batch, &now, &old) && batch.used == 10);
	assert(batch.words[2] == (1U << 16) && batch.words[3] == (3U << 16 | OS_FB_MAX_DAMAGE));
	assert(i915_blt_end(&batch));
	/* Separate spans still exceed the batch budget. */
	for (unsigned i = 0; i < now.count; i++) {
		now.damage[i].x = old.damage[i].x = 2 * i;
		old.damage[i].y = 3;
	}
	assert(i915_blt_begin(&batch, &gt, src, dst));
	assert(i915_blt_present(&batch, &now, &old) && batch.used == 10);
	assert(!batch.words[2] && batch.words[3] == (2080U << 16 | 3120));
	assert(i915_blt_end(&batch));
	assert(i915_buffer_create(&pair[0], src.pitch, src.height));
	assert(i915_buffer_create(&pair[1], dst.pitch, dst.height));
	assert(i915_blt_begin(&batch, &gt, src, dst));
	assert(i915_blt_clear(&batch, 0));
	assert(i915_blt_copy(&batch, (struct os_framebuffer_damage){0, 0, 3120, 2080}));
	assert(!i915_blt_stage(&pool, pair, &batch));
	assert(i915_blt_end(&batch));
	pin_limit = pins + 4;
	assert(!i915_blt_stage(&pool, pair, &batch) && !pool.object);
	assert(pins == src.pages + dst.pages && allocs == pins);
	pin_limit = pins + 36;
	assert(!i915_blt_stage(&pool, pair, &batch) && !pool.object);
	assert(pins == src.pages + dst.pages && allocs == pins);
	pin_limit = PAGE_COUNT;
	batch.gt.estimated = true;
	assert(!i915_blt_stage(&pool, pair, &batch) && !pool.object);
	assert(pins == src.pages + dst.pages && allocs == pins);
	batch.gt.estimated = false;
	assert(i915_blt_stage(&pool, pair, &batch));
	assert(pool.pinned == 38 && !walk(&pool, 0));
	const uint32_t *regs = (void *)ram[pool.object->pages[33] / 4096];
	const uint32_t *ring = (void *)ram[pool.object->pages[36] / 4096];
	assert(regs[51] == pool.object->pages[0] && !regs[49]);
	assert(ring[6] == I915_BLT_BATCH && !walk(&pool, regs[9]));
	assert(ring[17] == regs[9] + 4096 + 4 && !walk(&pool, ring[17] - 4));
	for (unsigned i = 0; i < 2; i++) {
		uint32_t base = i ? dst.address : src.address;
		assert(!walk(&pool, base - 4096));
		for (unsigned j = 0; j < pair[i].pinned; j++)
			assert(walk(&pool, base + j * 4096) ==
			    (pair[i].object->pages[j] | (i ? 0x13 : 0x11)));
		assert(!walk(&pool, base + pair[i].pinned * 4096));
	}
	uint64_t cmd = walk(&pool, I915_BLT_BATCH);
	assert((cmd & 4095) == 0x11 && cmd / 4096 < PAGE_COUNT);
	assert(!memcmp(ram[cmd / 4096], batch.words, batch.used * 4));
	assert(!walk(&pool, I915_BLT_BATCH + 4096));
	assert(i915_buffer_release(&pool));
	assert(i915_buffer_release(&pair[0]) && i915_buffer_release(&pair[1]));
	assert(!pins && !allocs && !objects);
}

static void test_guc_binding(void)
{
	struct i915_buffer pool = {0};
	uint64_t entries[12] = {0};
	struct i915_binding w[2] = {{entries + 7, 5, 0, NULL}, {entries, 7, 0, NULL}};
	assert(i915_buffer_create(&pool, 4096, 8));
	assert(i915_buffer_flush(&pool));
	for (unsigned i = 0; i < 12; i++) {
		entries[i] = 2;
		assert(!i915_guc_bind(&pool, w) && !pool.bound && !w[0].installed);
		entries[i] = 0;
	}
	w[0].entries--;
	assert(!i915_guc_bind(&pool, w));
	w[0].entries++;
	uint64_t prior[12];
	for (unsigned j = 0; j < 12; j++)
		entries[j] = prior[j] = 0x9754200000000000ULL + j;
	w[0].original = prior + 7;
	w[1].original = prior;
	entries[6]++;
	assert(!i915_guc_bind(&pool, w) && entries[7] == prior[7]);
	entries[6]--;
	assert(i915_guc_bind(&pool, w) && i915_guc_unbind(&pool, w));
	for (unsigned j = 0; j < 12; j++) {
		assert(entries[j] == prior[j]);
		entries[j] = 0;
	}
	w[0].original = w[1].original = NULL;
	assert(i915_guc_bind(&pool, w) && pool.bound && !i915_buffer_release(&pool));
	for (unsigned i = 0; i < 8; i++)
		assert(entries[i < 3 ? 8+i : i-2] == (pool.object->pages[i] | (2ULL << 52) | 1));
	assert(!entries[0] && !entries[6] && !entries[7] && !entries[11]);
	uint64_t saved = entries[3];
	entries[3] = 2;
	assert(!i915_guc_unbind(&pool, w) && pool.bound && !i915_buffer_release(&pool));
	assert(entries[3] == 2 && w[1].installed == 3 && !w[0].installed);
	entries[3] = saved;
	assert(i915_guc_unbind(&pool, w) && i915_buffer_release(&pool));
	for (unsigned i = 0; i < 12; i++)
		assert(!entries[i]);
	assert(!pins && !allocs && !objects);
}

static void test_binding(void)
{
	struct i915_buffer pair[2] = {0};
	uint64_t entries[2][8] = {0};
	struct i915_binding windows[2] = {{entries[0], 8, 0, NULL}, {entries[1], 8, 0, NULL}};
	for (unsigned i = 0; i < 2; i++)
		assert(i915_buffer_create(&pair[i], 4096, 6));
	for (unsigned i = 0; i < 8; i++) {
		entries[1][i] = 2;
		assert(!i915_bind_pair(pair, windows));
		assert(!pair[0].bound && !windows[0].installed && !entries[0][1]);
		entries[1][i] = 0;
	}
	windows[1].entries = entries[0] + 1;
	assert(!i915_bind_pair(pair, windows));
	windows[1].entries = entries[1];
	/* Force failure after the first buffer has been installed. */
	pair[1].pitch = 0;
	assert(!i915_bind_pair(pair, windows));
	assert(!pair[0].bound && !pair[1].bound && !windows[0].installed);
	pair[1].pitch = 4096;
	assert(i915_bind_pair(pair, windows));
	assert(!i915_bind_pair(pair, windows));
	for (unsigned i = 0; i < 2; i++) {
		assert(!entries[i][0] && !entries[i][7]);
		assert(!i915_buffer_release(&pair[i]));
		for (unsigned j = 1; j <= 6; j++)
			assert(entries[i][j] == (pair[i].object->pages[j-1] | (2ULL << 52) | 1));
	}
	uint64_t saved = entries[1][3];
	entries[1][3] = 123;
	assert(!i915_unbind_pair(pair, windows));
	assert(entries[1][3] == 123 && windows[1].installed == 3);
	assert(!i915_buffer_release(&pair[1]) && !pair[0].bound);
	entries[1][3] = saved;
	assert(i915_unbind_pair(pair, windows));
	for (unsigned i = 0; i < 2; i++) {
		assert(i915_buffer_release(&pair[i]));
		for (unsigned j = 0; j < 8; j++)
			assert(!entries[i][j]);
	}
	assert(!pins && !allocs && !objects);
}

static void test_drm_rect(void)
{
	struct drm_rect full = DRM_RECT_INIT(0, 0, 3120, 2080);
	struct drm_rect dst = DRM_RECT_INIT(-10, -5, 3140, 2090);
	struct drm_rect src = DRM_RECT_INIT(0, 0, 3140 << 16, 2090 << 16);
	assert(drm_rect_clip_scaled(&src, &dst, &full));
	assert(drm_rect_equals(&dst, &full));
	assert(src.x1 == (10 << 16) && src.y1 == (5 << 16));
	assert(drm_rect_calc_hscale(&src, &dst, 65536, 65536) == 65536);
	assert(drm_rect_calc_vscale(&src, &dst, 65536, 65536) == 65536);
	for (unsigned rot = 1; rot <= DRM_MODE_ROTATE_270; rot *= 2) {
		struct drm_rect box = DRM_RECT_INIT(11, 42, 600, 440), orig = box;
		drm_rect_rotate(&box, 3120, 2080, rot | DRM_MODE_REFLECT_X);
		drm_rect_rotate_inv(&box, 3120, 2080, rot | DRM_MODE_REFLECT_X);
		assert(drm_rect_equals(&box, &orig));
	}
}

struct fd_object *
fd_object_create(const struct fd_operations *ops, void *ctx)
{
	struct fd_object *fd = kheap_alloc(sizeof(*fd));
	*fd = (struct fd_object){ .operations = ops, .context = ctx };
	return fd;
}

static struct i915_snapshot snapshot;
const struct i915_snapshot *i915_boot_snapshot(void) { return &snapshot; }

bool framebuffer_device_info(struct os_framebuffer_info *info)
{
	*info = (struct os_framebuffer_info){
		.width = 3120, .height = 2080, .bits_per_pixel = 32,
		.red_mask_size = 8, .green_mask_size = 8, .blue_mask_size = 8,
		.red_mask_shift = 16, .green_mask_shift = 8
	};
	return true;
}

bool i915_flip_leave(const struct shm_object *source)
{
	assert(source);
	return true;
}

static const struct shm_object *expected_fb;
int framebuffer_device_present_object(const struct os_framebuffer_present *req,
    const struct shm_object *object)
{
	assert(object == expected_fb && req->pitch == 12480);
	return framebuffer_damage_valid(3120, 2080, req) ? 0 : -EINVAL;
}

static bool copy_result(uint64_t dest, const void *value, size_t size)
{
	if (!dest)
		return false;
	memcpy((void *)(uintptr_t)dest, value, size);
	return true;
}

static void test_kms(struct fd_object *fd, uint32_t fb)
{
	uint8_t data[256];
	test_edid(data);
	assert(i915_panel_parse(data, sizeof(data), &snapshot.panel));
	struct drm_mode_card_res res = {0};
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, copy_result));
	assert(res.count_fbs == 1 && !res.count_connectors);
	snapshot.link.edid_index = 1;
	snapshot.refresh_millihz = snapshot.panel.modes[0].millihz;
	uint32_t f = 0, c = 0, e = 0, p = 0;
	res.fb_id_ptr = (uintptr_t)&f;
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, copy_result));
	assert(f == fb && res.count_connectors == 1 && res.count_encoders == 1 &&
	    res.count_crtcs == 1);
	assert(drm_mode_query(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, copy_result) == -EFAULT);
	res.connector_id_ptr = (uintptr_t)&c;
	res.encoder_id_ptr = (uintptr_t)&e;
	res.crtc_id_ptr = (uintptr_t)&p;
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, copy_result));
	assert(c && e && p && c != e && p != c && p != e);
	struct drm_mode_get_connector conn = { .connector_id = c };
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, copy_result));
	assert(conn.count_modes == 1 && conn.encoder_id == e && conn.connection == 1);
	struct drm_mode_modeinfo mode;
	uint32_t encoder = 0;
	conn.modes_ptr = (uintptr_t)&mode;
	conn.encoders_ptr = (uintptr_t)&encoder;
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, copy_result));
	assert(encoder == e && !strcmp(mode.name, "3120x2080") && mode.vrefresh == 120);
	struct drm_mode_get_encoder enc = { .encoder_id = e };
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETENCODER, &enc, copy_result));
	assert(enc.crtc_id == p && enc.possible_crtcs == 1);
	struct drm_mode_crtc crtc = { .crtc_id = p };
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETCRTC, &crtc, copy_result));
	assert(crtc.mode_valid && !crtc.fb_id && !memcmp(&crtc.mode, &mode, sizeof(mode)));
	crtc.crtc_id = c;
	assert(drm_mode_query(fd, DRM_IOCTL_MODE_GETCRTC, &crtc, copy_result) == -ENOENT);
	snapshot.link.edid_index = 2;
	assert(drm_mode_query(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, copy_result) == -ENOENT);
	snapshot.refresh_millihz = snapshot.panel.modes[1].millihz;
	assert(!drm_mode_query(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, copy_result));
	assert(mode.vrefresh == 60);
}

static unsigned wakeups, submissions;
static bool owner, reject;
uint64_t process_current_pid(void) { return 73; }
bool tty_console_graphics_owned(uint64_t pid) { return owner && pid == 73; }
void fd_readiness_wake(void) { wakeups++; }
int i915_compose(const struct shm_object *src, const struct os_framebuffer_present *update,
    const struct os_drm_compose *plan)
{
	assert(src == expected_fb && update->pitch == 12480);
	return i915_partition_valid(plan, 3120, 2080) ? 0 : -EINVAL;
}

int i915_page_flip(const struct shm_object *src, uint32_t pitch,
    uint32_t *sequence, uint64_t *ns)
{
	assert(src == expected_fb && pitch == 12480);
	if (reject)
		return -EIO;
	*sequence = UINT32_MAX + submissions++;
	*ns = 7123456789ULL;
	return 0;
}

static bool irq_enabled;
uint64_t i915_vblank_count(bool *enabled)
{
	*enabled = irq_enabled;
	return 0;
}

static void test_events(struct fd_object *a, struct fd_object *b, uint32_t id)
{
	struct drm_mode_crtc_page_flip flip = {
		.crtc_id = DRM_PIPE_A, .fb_id = id, .flags = DRM_MODE_PAGE_FLIP_EVENT
	};
	const struct fd_operations *ops = a->operations;
	struct drm_event_vblank events[16];
	size_t amount;
	assert(ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == -EACCES);
	owner = true;
	assert(ops->ioctl(b->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == -ENOENT);
	flip.reserved = 1;
	assert(ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == -EINVAL);
	flip.reserved = 0;
	reject = true;
	assert(ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == -EIO);
	assert(!wakeups && !ops->poll(a->context, FD_POLL_READ));
	reject = false;
	for (unsigned i = 0; i < 16; i++) {
		flip.user_data = (1ULL << 48) + i;
		assert(!ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip));
	}
	assert(ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == -EBUSY);
	assert(wakeups == 16 && submissions == 16);
	assert(!ops->poll(b->context, FD_POLL_READ));
	assert(ops->read(a->context, 0, events, 31, &amount) == -EINVAL);
	assert(ops->poll(a->context, FD_POLL_READ) == FD_POLL_READ);
	assert(!ops->read(a->context, 0, events, 33, &amount) && amount == 32);
	flip.user_data++;
	assert(!ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip));
	assert(!ops->read(a->context, 0, events, sizeof(events), &amount));
	assert(amount == sizeof(events));
	for (unsigned i = 0; i < 16; i++) {
		assert(events[i].sequence == i && events[i].crtc_id == DRM_PIPE_A);
		assert(events[i].base.type == DRM_EVENT_FLIP_COMPLETE && events[i].base.length == 32);
		assert(events[i].user_data == (1ULL << 48) + i + 1);
		assert(events[i].tv_sec == 7 && events[i].tv_usec == 123456);
	}
	flip.flags = 0;
	assert(!ops->ioctl(a->context, DRM_IOCTL_MODE_PAGE_FLIP, &flip));
	assert(submissions == 18 && wakeups == 17 && !ops->poll(a->context, FD_POLL_READ));
	union drm_wait_vblank wait = { .request = {
		.type = _DRM_VBLANK_EVENT | _DRM_VBLANK_RELATIVE,
		.sequence = 1, .signal = 0xfedcba9876543210ULL
	}};
	assert(ops->ioctl(a->context, DRM_IOCTL_WAIT_VBLANK, &wait) == -EOPNOTSUPP);
	irq_enabled = true;
	assert(!ops->ioctl(a->context, DRM_IOCTL_WAIT_VBLANK, &wait));
	assert(ops->ioctl(b->context, DRM_IOCTL_WAIT_VBLANK, &wait) == -EBUSY);
	drm_vblank_signal(true, 99, 1234567890);
	assert(wakeups == 18 && !ops->poll(b->context, FD_POLL_READ));
	assert(!ops->read(a->context, 0, events, sizeof(events), &amount) && amount == 32);
	assert(events[0].base.type == DRM_EVENT_VBLANK && events[0].sequence == 99);
	assert(events[0].user_data == wait.request.signal && events[0].tv_usec == 234567);
	assert(!ops->ioctl(a->context, DRM_IOCTL_WAIT_VBLANK, &wait));
	drm_vblank_signal(false, 0, 0);
	assert(ops->poll(a->context, FD_POLL_ERROR) == FD_POLL_ERROR);
	assert(ops->read(a->context, 0, events, sizeof(events), &amount) == -EIO);
	assert(!ops->ioctl(b->context, DRM_IOCTL_WAIT_VBLANK, &wait));
	assert(ops->read(a->context, 0, events, sizeof(events), &amount) == -EAGAIN);
}

static void test_gem(void)
{
	struct vnode node = { .type = VNODE_DEVICE };
	struct fd_object *a, *b;
	struct shm_object *view, *invalid;
	const unsigned rw = VMM_PROT_READ | VMM_PROT_WRITE;
	snapshot = (struct i915_snapshot){ .width = 3120, .height = 2080, .pitch = 12544 };
	assert(!drm_card_available());
	snapshot.verified_pages = 6370;
	assert(drm_card_available());
	assert(drm_card_open(&node, OS_O_RDONLY, &a) == -EACCES);
	assert(!drm_card_open(&node, OS_O_RDWR, &a));
	assert(!drm_card_open(&node, OS_O_RDWR, &b));
	int (*cmd)(void *, uint64_t, void *) = a->operations->ioctl;
	struct drm_mode_create_dumb req = { .width = UINT32_MAX, .height = 2080, .bpp = 32 };
	assert(cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req) == -EINVAL);
	req.width = 3120;
	req.bpp = UINT32_MAX;
	assert(cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req) == -EINVAL);
	req.bpp = 32;
	alloc_limit = 5;
	assert(cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req) == -ENOMEM);
	assert(!allocs);
	alloc_limit = PAGE_COUNT;
	assert(!cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req));
	assert(req.pitch == 12480 && req.size == 6338 * SHM_PAGE_SIZE);
	struct drm_mode_map_dumb map = { .handle = req.handle };
	assert(cmd(b->context, DRM_IOCTL_MODE_MAP_DUMB, &map) == -ENOENT);
	assert(!cmd(a->context, DRM_IOCTL_MODE_MAP_DUMB, &map));
	assert(map.offset && !(map.offset % SHM_PAGE_SIZE));
	assert(drm_card_view(b, req.size, rw, map.offset, &invalid) == -EINVAL);
	assert(drm_card_view(a, req.size - 1, rw, map.offset, &invalid) == -EINVAL);
	assert(drm_card_view(a, req.size, rw | 4, map.offset, &invalid) == -EACCES);
	assert(!drm_card_view(a, req.size, rw, map.offset, &view));
	assert(!ram[view->pages[0] / SHM_PAGE_SIZE][0]);
	struct drm_mode_fb_cmd2 fb = {
		.width = 3120, .height = 2080, .pixel_format = DRM_FORMAT_XRGB8888,
		.handles = {req.handle}, .pitches = {req.pitch + 64}
	};
	assert(cmd(a->context, DRM_IOCTL_MODE_ADDFB2, &fb) == -EINVAL);
	fb.pitches[0] = req.pitch;
	assert(!cmd(a->context, DRM_IOCTL_MODE_ADDFB2, &fb));
	assert(fb.fb_id && drm_framebuffer_id(a) == fb.fb_id && !drm_framebuffer_id(b));
	test_kms(a, fb.fb_id);
	struct drm_gem_close close = { .handle = req.handle };
	assert(!cmd(a->context, DRM_IOCTL_GEM_CLOSE, &close));
	assert(cmd(a->context, DRM_IOCTL_GEM_CLOSE, &close) == -ENOENT);
	expected_fb = view;
	test_events(a, b, fb.fb_id);
	struct os_drm_compose plan = {.fb_id = fb.fb_id, .fills = 1, .count = 1,
	    .damage_count = 1, .boxes = {{0, 0, 3120, 2080}}, .damage = {{0, 0, 1, 1}}};
	owner = false;
	assert(drm_compose(a, &plan) == -EPERM);
	owner = true;
	assert(drm_compose(b, &plan) == -ENOENT);
	assert(!drm_compose(a, &plan));
	plan.damage_count = 65;
	assert(drm_compose(a, &plan) == -EINVAL);
	assert(!drm_dirty_framebuffer(a, fb.fb_id, NULL, 0));
	assert(drm_dirty_framebuffer(b, fb.fb_id, NULL, 0) == -ENOENT);
	struct drm_clip_rect clip = {0, 0, 3121, 10};
	assert(drm_dirty_framebuffer(a, fb.fb_id, &clip, 1) == -EINVAL);
	clip.x2--;
	assert(!drm_dirty_framebuffer(a, fb.fb_id, &clip, 1));
	assert(!cmd(a->context, DRM_IOCTL_MODE_RMFB, &fb.fb_id));
	assert(drm_dirty_framebuffer(a, fb.fb_id, NULL, 0) == -ENOENT);
	assert(!cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req));
	assert(req.handle != close.handle);
	uint32_t second = req.handle;
	assert(drm_card_view(a, req.size, rw, map.offset, &invalid) == -EINVAL);
	assert(cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req) == -ENOMEM);
	struct drm_mode_destroy_dumb destroy = { .handle = second };
	assert(!cmd(a->context, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy));
	assert(cmd(a->context, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy) == -ENOENT);
	req.width = req.height = 1;
	for (unsigned i = 0; i < 16; i++) {
		assert(!cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req));
		assert(req.size == SHM_PAGE_SIZE && req.pitch == 64);
	}
	assert(cmd(a->context, DRM_IOCTL_MODE_CREATE_DUMB, &req) == -ENOSPC);
	assert(!req.handle && !req.size && !req.pitch);
	a->operations->close(a->context);
	b->operations->close(b->context);
	drm_vblank_signal(true, 102, 1234567890);
	assert(wakeups == 19);
	kheap_free(a);
	kheap_free(b);
	assert(view->references == 1 && allocs == view->page_count);
	assert(shm_object_release(view));
	assert(!allocs && !objects);
}

static void test_cursor(void)
{
	struct i915_flip_stats stats = {0};
	struct shm_object source = {0};
	struct i915_flip f = {.pipe = regs + 2, .width = 3120, .armed = true,
	    .stream = (uintptr_t)&source, .control = 0x84000000, .stride = 195,
	    .size = (2079U << 16) | 3119, .irq_surfaces = 0x1000100010001000ULL};
	f.buffers[0].height = 2080;
	memset(regs, 0, sizeof(regs));
	regs[2] = 0xc0000000;
	regs[0x180/4] = f.control;
	regs[0x188/4] = f.stride;
	regs[0x190/4] = f.size;
	regs[0x19c/4] = regs[0x1ac/4] = 0x10001000;
	uint64_t entries[12] = {0}, original[12] = {0};
	static uint32_t pixels[4096];
	struct os_drm_cursor cmd = {.op = OS_CURSOR_SET, .x = -5, .y = 7};
	i915_cursor_init(&f, &stats, 70000, entries, original);
	assert(i915_cursor_update(&source, &cmd, pixels) == -EOPNOTSUPP && !pins);
	regs[0x140/4] = 0x80000005;
	regs[0x17c/4] = 0x007f0060;
	regs[0x80/4] = 0x27;
	i915_cursor_init(&f, &stats, 70000, entries, original);
	assert(!strcmp(stats.cursor_status, "firmware busy") && !pins);
	regs[0x80/4] = 0;
	i915_cursor_init(&f, &stats, 70000, entries, original);
	pixels[0] = 0xff123456;
	assert(!i915_cursor_update(&source, &cmd, pixels) && pins == 8);
	assert(regs[0x88/4] == 0x78005 && regs[0xac/4] == 70001U * 4096);
	assert(*(uint32_t *)ram[(entries[1] >> 12) & 0xffff] == pixels[0]);
	assert(!i915_cursor_update(&source, &cmd, pixels));
	assert(regs[0xac/4] == 70007U * 4096);
	cmd.op = OS_CURSOR_MOVE;
	cmd.y = -64;
	assert(i915_cursor_update(&source, &cmd, NULL) == -EINVAL);
	cmd.y = -63;
	assert(!i915_cursor_update(&source, &cmd, NULL));
	assert(regs[0x88/4] == 0x803f8005 && stats.cursor_images == 2 && stats.cursor_moves == 3);
	i915_cursor_hide();
	assert(!regs[0x80/4] && !regs[0xac/4] && !regs[0x84/4]);
	cmd.op = OS_CURSOR_SET;
	assert(!i915_cursor_update(&source, &cmd, pixels));
	entries[7] ^= 1;
	cmd.op = OS_CURSOR_MOVE;
	assert(i915_cursor_update(&source, &cmd, NULL) == -EIO);
	assert(!regs[0x80/4] && !regs[0xac/4] && pins == 8);
}

int main(void)
{
	test_drm_rect();
	test_alloc();
	test_damage();
	test_guc_binding();
	test_binding();
	test_flip();
	test_ppgtt();
	enum { COUNT = 12544 * 2080 / 4096 + 2 };
	static uint64_t copies[2][COUNT];
	struct i915_binding windows[2] = {{copies[0], COUNT, 0, NULL}, {copies[1], COUNT, 0, NULL}};
	assert(strstr(i915_buffer_test(12544, 2080, windows, false, NULL), "released"));
	for (unsigned j = 0; j < COUNT; j++)
		assert(!copies[0][j] && !copies[1][j]);
	pin_limit = 6500;
	assert(strstr(i915_buffer_test(12544, 2080, windows, false, NULL), "failed"));
	assert(!pins && !allocs && !objects);
	test_gem();
	test_cursor();
	return 0;
}
