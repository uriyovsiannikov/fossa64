// SPDX-License-Identifier: BSD-2-Clause
/* System memory only. See README.md for the MTL GGTT layout. */
#include "scanout.h"
#include "abi/drm.h"
#include "blt.h"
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

static bool
pin_buffer(struct i915_buffer *buffer, uint32_t pitch, uint32_t height,
    const struct shm_object *source)
{
	uint64_t bytes = (uint64_t)pitch * height;
	if (!buffer || buffer->object || buffer->bound || buffer->pinned ||
	    !bytes || bytes > SCANOUT_MAX || (pitch & 63U) ||
	    !dma_identity_addressing_available())
		return false;

	/* System pages need not be physically adjacent. The GGTT supplies
	 * contiguity to the display engine, including a partial last page. */
	size_t count = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	if (source) {
		/* The caller owns a reference. Only the refcount is mutable here. */
		if (source->file || !source->writable || source->page_count != count ||
		    !shm_object_retain((struct shm_object *)source))
			return false;
		buffer->object = (struct shm_object *)source;
		buffer->imported = true;
	} else if (!shm_object_create(count, &buffer->object))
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
i915_source_pin(struct i915_buffer *buffer, const struct shm_object *source,
    uint32_t pitch, uint32_t height)
{
	return source && pin_buffer(buffer, pitch, height, source);
}

bool
i915_buffer_create(struct i915_buffer *buffer, uint32_t pitch, uint32_t height)
{
	return pin_buffer(buffer, pitch, height, NULL);
}

bool
i915_buffer_pte(const struct i915_buffer *buffer, size_t index, uint64_t *pte)
{
	if (!buffer || !buffer->object || !pte || buffer->imported || !buffer->pitch ||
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

/* The caller still fences the entire upload before BCS submission.
 * Keep ordinary CLFLUSH on CPUs without the pipelined instruction. */
static bool
flushopt_available(void)
{
	uint32_t a = 0, b, c, d;
	__asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
	if (a < 7)
		return false;
	a = 7;
	c = 0;
	__asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	return (b & (1U << 23)) != 0;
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
	uint64_t base, size_t pitch, const struct os_framebuffer_damage *rect, bool opt)
{
	size_t span = (size_t)rect->width * 4, rows = rect->height;
	/* Packed rows form one span, still split at both objects' page boundaries. */
	if (!rect->x && span == pitch && pitch == buffer->pitch) {
		span *= rows;
		rows = 1;
	}
	for (size_t y = rect->y; y < (size_t)rect->y + rows; y++) {
		size_t src = y * pitch + (size_t)rect->x * 4;
		size_t dst = y * buffer->pitch + (size_t)rect->x * 4;
		size_t left = span;
		while (left) {
			size_t bytes = SHM_PAGE_SIZE - src % SHM_PAGE_SIZE;
			size_t room = SHM_PAGE_SIZE - dst % SHM_PAGE_SIZE;
			if (bytes > room)
				bytes = room;
			if (bytes > left)
				bytes = left;
			uintptr_t to = page_address(buffer->object, base, dst);
			if (!buffer->imported)
				x86_copy_ram((void *)to, (const void *)page_address(source, base, src), bytes);
			/* The display can bypass the CPU's write-back cache. */
			for (uintptr_t line = to & ~(uintptr_t)(CACHE_LINE - 1);
			    line < to + bytes; line += CACHE_LINE) {
				if (opt)
					__asm__ volatile ("clflushopt (%0)" : : "r"(line) : "memory");
				else
					__asm__ volatile ("clflush (%0)" : : "r"(line) : "memory");
			}
			src += bytes;
			dst += bytes;
			left -= bytes;
		}
	}
}

/* Only merge validated rectangles whose union is itself a rectangle.
 * Reading across a gap could pick up unreported changes in shared memory. */
static bool
merge_damage(struct os_framebuffer_damage *a, const struct os_framebuffer_damage *b)
{
	uint32_t ax = a->x + a->width, ay = a->y + a->height;
	uint32_t bx = b->x + b->width, by = b->y + b->height;
	if (a->x <= b->x && a->y <= b->y && ax >= bx && ay >= by)
		return true;
	if (b->x <= a->x && b->y <= a->y && bx >= ax && by >= ay) {
		*a = *b;
		return true;
	}
	if (a->y == b->y && ay == by && a->x <= bx && b->x <= ax) {
		a->x = a->x < b->x ? a->x : b->x;
		a->width = (ax > bx ? ax : bx) - a->x;
		return true;
	}
	if (a->x == b->x && ax == bx && a->y <= by && b->y <= ay) {
		a->y = a->y < b->y ? a->y : b->y;
		a->height = (ay > by ? ay : by) - a->y;
		return true;
	}
	return false;
}

/* At most two validated lists. A merge can bridge earlier disjoint spans. */
static unsigned
append_damage(struct os_framebuffer_damage *out, unsigned count,
    const struct os_framebuffer_present *update)
{
	for (unsigned i = 0; i < update->count; i++) {
		struct os_framebuffer_damage r = update->damage[i];
		for (unsigned j = 0; j < count; ) {
			if (merge_damage(&r, &out[j])) {
				out[j] = out[--count];
				j = 0;
			} else
				j++;
		}
		out[count++] = r;
	}
	return count;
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
	struct os_framebuffer_damage rects[2 * OS_FB_MAX_DAMAGE];
	unsigned start = batch->used, count = 0;
	if (previous) {
		count = append_damage(rects, 0, previous);
		count = append_damage(rects, count, update);
	}
	const unsigned capacity = sizeof(batch->words) / sizeof(batch->words[0]);
	if (start > capacity - 12)
		return false;
	if (!previous || count > (capacity - start - 2) / 10) {
		struct os_framebuffer_damage full = {0, 0, batch->src.width, batch->src.height};
		return i915_blt_copy(batch, full);
	}
	for (unsigned i = 0; i < count; i++)
		if (!i915_blt_copy(batch, rects[i]))
			goto rollback;
	return true;
rollback:
	batch->used = start;
	return false;
}

static bool
upload_valid(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous)
{
	if (!buffer || !buffer->object || !source ||
	    (buffer->imported ? (source != buffer->object || !update || update->pitch != buffer->pitch) :
	    source == buffer->object) ||
	    width > buffer->pitch / 4 || buffer->object->page_count != buffer->pinned ||
	    !framebuffer_damage_valid(width, buffer->height, update) ||
	    (previous && !framebuffer_damage_valid(width, buffer->height, previous)) ||
	    source->page_count < (update->pitch * buffer->height + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE ||
	    !cache_flush_available())
		return false;
	return true;
}


static uint64_t
upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous, bool full)
{
	if (!upload_valid(buffer, width, source, update, previous) || buffer->imported)
		return 0;
	struct os_framebuffer_damage rects[2 * OS_FB_MAX_DAMAGE];
	unsigned count = 0;
	if (full)
		rects[count++] = (struct os_framebuffer_damage){0, 0, width, buffer->height};
	else {
		if (previous)
			count = append_damage(rects, 0, previous);
		count = append_damage(rects, count, update);
	}
	bool opt = flushopt_available();
	uint64_t base = vmm_hhdm_offset(), bytes = 0;
	for (unsigned i = 0; i < count; i++) {
		upload_rect(buffer, source, base, update->pitch, &rects[i], opt);
		bytes += (uint64_t)rects[i].width * rects[i].height * 4;
	}
	__asm__ volatile ("mfence" ::: "memory");
	return bytes;
}

bool
i915_buffer_upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update,
	const struct os_framebuffer_present *previous)
{
	return upload(buffer, width, source, update, previous, !previous) != 0;
}

uint64_t
i915_stage_upload(struct i915_buffer *buffer, uint32_t width,
	const struct shm_object *source, const struct os_framebuffer_present *update, bool full)
{
	return upload(buffer, width, source, update, NULL, full);
}

/* The first two latches and a command-budget fallback need a complete
 * frame. Non-overlap plus exact area proves coverage without a bitmap. */
bool
i915_partition_valid(const struct os_drm_compose *p, uint32_t width, uint32_t height)
{
	if (!p || (!p->fills && !p->moves) || p->fills > p->count || p->count > OS_DRM_BOXES ||
	    p->moves > p->count - p->fills || (p->moves && !p->dx && !p->dy))
		return false;
	uint64_t area = 0;
	for (unsigned i = 0; i < p->count; i++) {
		const struct drm_clip_rect *a = &p->boxes[i];
		if (a->x1 >= a->x2 || a->y1 >= a->y2 || a->x2 > width || a->y2 > height)
			return false;
		if (i >= p->fills && i - p->fills < p->moves &&
		    (a->x1 < p->dx || a->y1 < p->dy ||
		    (uint32_t)(a->x2 - p->dx) > width || (uint32_t)(a->y2 - p->dy) > height))
			return false;
		area += (uint64_t)(a->x2 - a->x1) * (a->y2 - a->y1);
		for (unsigned j = 0; j < i; j++) {
			const struct drm_clip_rect *b = &p->boxes[j];
			if (a->x1 < b->x2 && b->x1 < a->x2 && a->y1 < b->y2 && b->y1 < a->y2)
				return false;
		}
	}
	return area == (uint64_t)width * height;
}

/* Count only actual intersections. A small cursor can cross a highly
 * fragmented desktop without forcing all windows to be uploaded again. */
static bool
partition_fits(const struct os_drm_compose *plan,
    const struct os_framebuffer_damage *damage, unsigned count)
{
	unsigned words = 2;
	for (unsigned i = 0; i < plan->count; i++) {
		const struct drm_clip_rect *b = &plan->boxes[i];
		for (unsigned j = 0; j < count; j++) {
			const struct os_framebuffer_damage *d = &damage[j];
			if (d->x < b->x2 && d->x + d->width > b->x1 &&
			    d->y < b->y2 && d->y + d->height > b->y1) {
				words += i < plan->fills ? 16 : 10;
				if (words > 1024)
					return false;
			}
		}
	}
	return true;
}

/* Called with a validated, immutable kernel copy of the partition. */
bool
i915_stage_partition(struct i915_blt_batch *batch, struct i915_buffer *buffer,
    const struct shm_object *source, const struct os_framebuffer_present *update,
    const struct os_framebuffer_present *previous, const struct os_drm_compose *plan,
    struct i915_flip_stats *stats)
{
	if (!upload_valid(buffer, batch->src.width, source, update, previous) ||
	    buffer->pitch != batch->src.pitch || buffer->height != batch->src.height)
		return false;
	struct os_framebuffer_damage damage[2 * OS_FB_MAX_DAMAGE];
	unsigned count = 0;
	if (previous) {
		count = append_damage(damage, 0, previous);
		count = append_damage(damage, count, update);
	}
	/* Bound the worst case to a single batch even for fragmented clips. */
	_Static_assert(OS_DRM_BOXES * 16 + 2 <= 1024, "full partition fits");
	if (!count || (count * plan->count > OS_DRM_BOXES &&
	    !partition_fits(plan, damage, count))) {
		damage[0] = (struct os_framebuffer_damage){0, 0, batch->src.width, buffer->height};
		count = 1;
	}
	bool opt = flushopt_available();
	uint64_t base = vmm_hhdm_offset();
	for (unsigned i = 0; i < plan->count; i++) {
		const struct drm_clip_rect *b = &plan->boxes[i];
		for (unsigned j = 0; j < count; j++) {
			const struct os_framebuffer_damage *d = &damage[j];
			unsigned x = d->x > b->x1 ? d->x : b->x1;
			unsigned y = d->y > b->y1 ? d->y : b->y1;
			unsigned end = d->x + d->width, bottom = d->y + d->height;
			if (end > b->x2)
				end = b->x2;
			if (bottom > b->y2)
				bottom = b->y2;
			if (x >= end || y >= bottom)
				continue;
			struct os_framebuffer_damage r = {x, y, end - x, bottom - y};
			uint64_t pixels = (uint64_t)r.width * r.height;
			if (i < plan->fills) {
				if (!i915_blt_fill(batch, r, plan->color))
					return false;
				stats->direct_fills++;
				stats->fill_rects++;
				stats->fill_pixels += pixels;
			} else if (previous && buffer->imported && i - plan->fills < plan->moves) {
				/* History exists only after two latches from this stream.
				 * Otherwise the complete dumb FB is authoritative. */
				if (!i915_blt_move(batch, r, plan->dx, plan->dy))
					return false;
				stats->move_pixels += pixels;
			} else {
				if (!i915_blt_copy(batch, r))
					return false;
				upload_rect(buffer, source, base, update->pitch, &r, opt);
				if (buffer->imported)
					stats->direct_bytes += pixels * 4;
				else
					stats->upload_bytes += pixels * 4;
			}
		}
	}
	__asm__ volatile ("mfence" ::: "memory");
	stats->last_fill = true;
	return true;
}

/* Verify every pixel, including across discontiguous SHM pages. Small
 * spans are cheaper to leave on the existing ten-dword copy path. */
static bool
solid_color(const struct shm_object *source, size_t pitch,
    const struct os_framebuffer_damage *r, uint32_t *color)
{
	if (r->width * r->height < 256)
		return false;
	uint64_t base = vmm_hhdm_offset();
	size_t row = r->y * pitch + r->x * 4;
	*color = *(const uint32_t *)page_address(source, base, row);
	for (unsigned y = 0; y < r->height; y++, row += pitch) {
		size_t pos = row, end = row + r->width * 4;
		while (pos < end) {
			size_t bytes = SHM_PAGE_SIZE - pos % SHM_PAGE_SIZE;
			if (bytes > end - pos)
				bytes = end - pos;
			const uint32_t *pixels = (const void *)page_address(source, base, pos);
			for (size_t i = 0; i < bytes / 4; i++)
				if (pixels[i] != *color)
					return false;
			pos += bytes;
		}
	}
	return true;
}

bool
i915_stage_frame(struct i915_blt_batch *batch, struct i915_buffer *buffer,
    const struct shm_object *source, const struct os_framebuffer_present *update,
    const struct os_framebuffer_present *previous, bool seed, struct i915_flip_stats *stats)
{
	if (!batch || !batch->ready || batch->sealed || batch->used || !stats ||
	    !upload_valid(buffer, batch->src.width, source, update, previous) ||
	    buffer->pitch != batch->src.pitch || buffer->height != batch->src.height)
		return false;

	struct os_framebuffer_damage rects[2 * OS_FB_MAX_DAMAGE];
	unsigned count = 0;
	if (previous && !seed) {
		count = append_damage(rects, 0, previous);
		count = append_damage(rects, count, update);
	}
	const unsigned room = sizeof(batch->words) / sizeof(*batch->words) - 2;
	bool overflow = count > room / 10;
	if (!count || overflow) {
		rects[0] = (struct os_framebuffer_damage){0, 0, batch->src.width, buffer->height};
		count = 1;
	}

	bool fill[2 * OS_FB_MAX_DAMAGE];
	unsigned fills = 0;
	uint64_t pixels = 0, bytes = 0;
	for (unsigned i = 0; i < count; i++) {
		uint32_t color;
		/* Reserve space for a copy for every remaining rectangle. */
		fill[i] = room - batch->used >= 16 + 10 * (count - i - 1) &&
		    solid_color(source, update->pitch, &rects[i], &color);
		if (fill[i]) {
			if (!i915_blt_fill(batch, rects[i], color))
				return false;
			fills++;
			pixels += (uint64_t)rects[i].width * rects[i].height;
		} else if (!i915_blt_copy(batch, rects[i]))
			return false;
	}

	/* A fill bypasses staging. Refresh every copy span alongside it and
	 * on the following frame, when that damage is replayed to the other
	 * target. Older stale pixels are outside both damage lists. A budget
	 * fallback can read those pixels, so always reseed for a full fallback. */
	/* For direct reads flush every actual BLT span, including history. */
	if (buffer->imported || fills || stats->last_fill) {
		bool opt = flushopt_available();
		uint64_t base = vmm_hhdm_offset();
		for (unsigned i = 0; i < count; i++) {
			if (fill[i])
				continue;
			upload_rect(buffer, source, base, update->pitch, &rects[i], opt);
			bytes += (uint64_t)rects[i].width * rects[i].height * 4;
		}
		if (bytes)
			__asm__ volatile ("mfence" ::: "memory");
	} else {
		bytes = i915_stage_upload(buffer, batch->src.width, source, update, seed || overflow);
		if (!bytes)
			return false;
	}
	if (buffer->imported)
		stats->direct_bytes += bytes;
	else {
		if (bytes && (seed || overflow || (!previous && stats->last_fill)))
			stats->staging_seeds++;
		stats->upload_bytes += bytes;
	}
	stats->fill_rects += fills;
	stats->fill_pixels += pixels;
	stats->last_fill = fills != 0;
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
