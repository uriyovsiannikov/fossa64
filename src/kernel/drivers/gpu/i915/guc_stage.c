// SPDX-License-Identifier: BSD-2-Clause
/* Boot-time RAM trial only. No GT register access or DMA. */
#include <string.h>
#include "kernel/boot.h"
#include "kernel/vmm.h"
#include "guc.h"
#include "scanout.h"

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

	/* The DMA transfer ends before the signature. Keep the latter in
	 * place for the separate GGTT signature pointer used on MTL. */
	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned count = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	if (!i915_buffer_create(&pool, SHM_PAGE_SIZE, count)) {
		g->status = "firmware pin failed";
		return;
	}
	bool copied = true;
	for (unsigned i = 0; i < count; i++) {
		uint64_t pte;
		if (!i915_buffer_pte(&pool, i, &pte) ||
		    pte != (pool.object->pages[i] | (2ULL << 52) | 1)) {
			copied = false;
			g->status = "firmware GGTT layout failed";
			break;
		}
		void *dst = (void *)(uintptr_t)(vmm_hhdm_offset() + pool.object->pages[i]);
		size_t n = bytes < SHM_PAGE_SIZE ? bytes : SHM_PAGE_SIZE;
		memcpy(dst, src, n);
		if (memcmp(dst, src, n)) {
			copied = false;
			g->status = "firmware copy failed";
			break;
		}
		src += n;
		bytes -= n;
	}
	if (!i915_buffer_release(&pool))
		g->status = "firmware release failed";
	else if (copied && !bytes) {
		g->staged = true;
		g->status = "staged in RAM, upload off";
	}
}
