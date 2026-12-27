// SPDX-License-Identifier: BSD-2-Clause
/* System memory only. See README.md for the MTL GGTT layout. */
#include "scanout.h"
#include "blt.h"
#include <drm/drm_rect.h>
#include "kernel/dma.h"
#include "kernel/pmm.h"
#include "kernel/vmm.h"
#include "kernel/framebuffer_device.h"
#include "arch/x86_64/copy.h"

#define SCANOUT_MAX (32U << 20)
#define DMA_LIMIT (1ULL << 46)
#define PAT_UC (2ULL << 52)
#define PRESENT 1ULL

_Static_assert(PMM_PAGE_SIZE == 4096 && SHM_PAGE_SIZE == PMM_PAGE_SIZE,
    "GGTT and system pages must agree");

bool
i915_buffer_release(struct i915_buffer *buffer)
{
	if (!buffer || buffer->bound)
		return false;
	while (buffer->pinned) {
		uint64_t page = buffer->object->pages[buffer->pinned - 1];
		if (!pmm_dma_unpin_contiguous(page, 1))
			return false;
		buffer->pinned--;
	}
	if (buffer->object && !shm_object_release(buffer->object))
		return false;
	*buffer = (struct i915_buffer){0};
	return true;
}

bool
i915_buffer_create(struct i915_buffer *buffer, uint32_t pitch, uint32_t height)
{
	uint64_t bytes = (uint64_t)pitch * height;
	if (!buffer || buffer->object || buffer->bound || buffer->pinned ||
	    !bytes || bytes > SCANOUT_MAX || (pitch & 63U) ||
	    !dma_identity_addressing_available())
		return false;

	/* System pages need not be physically adjacent. The GGTT supplies
	 * contiguity to the display engine, including a partial last page. */
	size_t count = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	if (!shm_object_create(count, &buffer->object))
		return false;
	while (buffer->pinned < count) {
		uint64_t page = buffer->object->pages[buffer->pinned];
		if (page >= DMA_LIMIT || (page & (SHM_PAGE_SIZE - 1)) ||
		    !pmm_dma_pin_contiguous(page, 1)) {
			/* If unpin ever fails, keep the remaining pages owned. */
			(void)i915_buffer_release(buffer);
			return false;
		}
		buffer->pinned++;
	}
	buffer->pitch = pitch;
	buffer->height = height;
	return true;
}

bool
i915_buffer_pte(const struct i915_buffer *buffer, size_t index, uint64_t *pte)
{
	if (!buffer || !buffer->object || !pte || !buffer->pitch ||
	    index >= buffer->pinned || buffer->pinned != buffer->object->page_count)
		return false;
	/* The LM bit stays clear. The CPU must flush WB stores before scanout. */
	*pte = buffer->object->pages[index] | PAT_UC | PRESENT;
	return true;
}

#define CACHE_LINE 64U

static bool
cache_flush_available(void)
{
	uint32_t a = 1, b, c, d;
	__asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
	return (d & (1U << 19)) && ((b >> 8) & 255U) * 8 == CACHE_LINE;
}

static uintptr_t
page_address(const struct shm_object *object, uint64_t base, size_t offset)
{
	return base + object->pages[offset / SHM_PAGE_SIZE] + offset % SHM_PAGE_SIZE;
}

bool
i915_buffer_flush(const struct i915_buffer *buffer)
{
	if (!buffer || !buffer->object || !buffer->pinned || buffer->bound ||
	    buffer->pinned != buffer->object->page_count || !cache_flush_available())
		return false;
	uint64_t base = vmm_hhdm_offset();
	for (size_t i = 0; i < buffer->pinned; i++) {
		uintptr_t page = page_address(buffer->object, base, i * SHM_PAGE_SIZE);
		for (size_t j = 0; j < SHM_PAGE_SIZE; j += CACHE_LINE)
			__asm__ volatile ("clflush (%0)" : : "r"(page + j) : "memory");
	}
	__asm__ volatile ("mfence" ::: "memory");
	return true;
}

static void
upload_rect(struct i915_buffer *buffer, const struct shm_object *source,
	uint64_t base, size_t pitch, const struct os_framebuffer_damage *rect)
{
	for (size_t y = rect->y; y < (size_t)rect->y + rect->height; y++) {
		size_t src = y * pitch + (size_t)rect->x * 4;
		size_t dst = y * buffer->pitch + (size_t)rect->x * 4;
		size_t left = (size_t)rect->width * 4;
		while (left) {
			size_t bytes = SHM_PAGE_SIZE - src % SHM_PAGE_SIZE;
			size_t room = SHM_PAGE_SIZE - dst % SHM_PAGE_SIZE;
			if (bytes > room)
				bytes = room;
			if (bytes > left)
				bytes = left;
			uintptr_t to = page_address(buffer->object, base, dst);
			x86_copy_ram((void *)to, (const void *)page_address(source, base, src), bytes);
			/* The display can bypass the CPU's write-back cache. */
			for (uintptr_t line = to & ~(uintptr_t)(CACHE_LINE - 1);
			    line < to + bytes; line += CACHE_LINE)
				__asm__ volatile ("clflush (%0)" : : "r"(line) : "memory");
			src += bytes;
			dst += bytes;
			left -= bytes;
		}
	}
}

/* Validated framebuffer spans fit in signed DRM coordinates. Avoid
 * copying and flushing old damage already covered by this update. */
static bool
covered(const struct os_framebuffer_damage *old, const struct os_framebuffer_present *update)
{
	struct drm_rect prior = DRM_RECT_INIT(old->x, old->y, old->width, old->height);
	for (unsigned i = 0; i < update->count; i++) {
		const struct os_framebuffer_damage *r = &update->damage[i];
		struct drm_rect overlap = DRM_RECT_INIT(r->x, r->y, r->width, r->height);
		if (drm_rect_intersect(&overlap, &prior) && drm_rect_equals(&overlap, &prior))
			return true;
	}
	return false;
}

/* Translate validated screen coordinates only. The caller owns the PPGTT
 * mappings and the present request's userspace base never enters a packet.
 * As with i915_buffer_upload, a back buffer can be two frames old. */
bool
i915_blt_present(struct i915_blt_batch *batch, const struct os_framebuffer_present *update,
    const struct os_framebuffer_present *previous)
{
	if (!batch || !batch->ready || batch->sealed ||
	    !framebuffer_damage_valid(batch->src.width, batch->src.height, update) ||
	    update->pitch != batch->src.pitch ||
	    (previous && !framebuffer_damage_valid(batch->src.width, batch->src.height, previous)))
		return false;

	/* Reserve the terminator. If two valid lists exceed the one-page
	 * command budget, emit one full copy instead of truncating damage. */
	unsigned start = batch->used, count = update->count;
	if (previous)
		for (unsigned i = 0; i < previous->count; i++)
			count += !covered(&previous->damage[i], update);
	const unsigned capacity = sizeof(batch->words) / sizeof(batch->words[0]);
	if (start > capacity - 12)
		return false;
	if (!previous || count > (capacity - start - 2) / 10) {
		struct os_framebuffer_damage full = {0, 0, batch->src.width, batch->src.height};
		return i915_blt_copy(batch, full);
	}
	for (unsigned i = 0; i < previous->count; i++)
		if (!covered(&previous->damage[i], update) &&
		    !i915_blt_copy(batch, previous->damage[i]))
			goto rollback;
	for (unsigned i = 0; i < update->count; i++)
		if (!i915_blt_copy(batch, update->damage[i]))
			goto rollback;
	return true;
rollback:
	batch->used = start;
	return false;
}

bool
i915_buffer_upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous)
{
	if (!buffer || !buffer->object || !source || source == buffer->object ||
	    width > buffer->pitch / 4 || buffer->object->page_count != buffer->pinned ||
	    !framebuffer_damage_valid(width, buffer->height, update) ||
	    (previous && !framebuffer_damage_valid(width, buffer->height, previous)) ||
	    source->page_count < (update->pitch * buffer->height + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE ||
	    !cache_flush_available())
		return false;

	uint64_t base = vmm_hhdm_offset();
	if (!previous) {
		struct os_framebuffer_damage full = {0, 0, width, buffer->height};
		upload_rect(buffer, source, base, update->pitch, &full);
	} else {
		/* The inactive surface is two frames old. Both damage lists
		 * refer to screen coordinates in the newest source image. */
		for (unsigned i = 0; i < previous->count; i++)
			if (!covered(&previous->damage[i], update))
				upload_rect(buffer, source, base, update->pitch, &previous->damage[i]);
		for (unsigned i = 0; i < update->count; i++)
			upload_rect(buffer, source, base, update->pitch, &update->damage[i]);
	}
	__asm__ volatile ("mfence" ::: "memory");
	return true;
}

/* Boot-time trial only. No display or command submission references these ranges. */
const char *
i915_buffer_test(uint32_t pitch, uint32_t height, struct i915_binding windows[2],
	bool live, struct i915_snapshot *trial)
{
	/* Keep ownership records even on failed hardware rollback. */
	static struct i915_buffer pair[2];
	if (pair[0].object || pair[1].object)
		return "previous GGTT trial still owns buffers";
	const char *result = live ? "hardware GGTT bound, restored and released" :
	    "two buffers bound in GGTT copies, restored and released";
	if (!dma_identity_addressing_available())
		return "identity DMA unavailable";
	for (unsigned i = 0; i < 2; i++) {
		if (!i915_buffer_create(&pair[i], pitch, height)) {
			result = "system buffer allocation or pin failed";
			break;
		}
	}
	if (pair[0].pitch && pair[1].pitch) {
		bool installed = i915_bind_pair(pair, windows);
		if (installed && !live && trial)
			trial->memory.blt_status = i915_blt_trial(trial, pair);
		if (!installed)
			result = "GGTT binding failed";
		else if (!i915_unbind_pair(pair, windows))
			result = "GGTT restore failed";
		if (live) {
			__asm__ volatile ("mfence" ::: "memory");
			for (unsigned i = 0; i < 2; i++) {
				if (windows[i].installed)
					return "GGTT conflict, both buffers retained";
				if (installed)
					for (size_t j = 0; j < windows[i].count; j++)
						if (windows[i].entries[j])
							return "GGTT changed after restore, buffers retained";
			}
		}
	}
	for (unsigned i = 0; i < 2; i++)
		if (!i915_buffer_release(&pair[i]))
			result = "system buffer release failed";
	return result;
}
