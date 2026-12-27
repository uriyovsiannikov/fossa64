// SPDX-License-Identifier: BSD-2-Clause
/* System memory only. See README.md for the MTL GGTT layout. */
#include "scanout.h"
#include "kernel/dma.h"
#include "kernel/pmm.h"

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
