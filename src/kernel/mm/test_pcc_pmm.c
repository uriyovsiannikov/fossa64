#include <assert.h>
#include <stdio.h>
#include "kernel/pmm.h"

static unsigned notifications;
void kheap_pages_available(void) { notifications++; }

int
main(void)
{
	static _Alignas(4096) uint8_t ram[32 * PMM_PAGE_SIZE];
	struct limine_memmap_entry range = {
		.base = 0, .length = sizeof(ram), .type = LIMINE_MEMMAP_USABLE
	};
	struct limine_memmap_entry *entries[] = {&range};
	struct limine_memmap_response map = {.entry_count = 1, .entries = entries};
	struct boot_info boot = {.memmap = &map, .hhdm_offset = (uintptr_t)ram};
	struct bootstrap_allocator allocator;
	assert(bootstrap_allocator_init(&allocator, &boot));
	assert(pmm_init(&boot, &allocator));

	uint64_t original = pmm_free_pages();
	uint64_t start;
	assert(!pmm_reserve_code(0)); // bitmap and pin metadata
	assert(!pmm_reserve_code(PMM_PAGE_SIZE)); // unallocated
	assert(pmm_alloc_contiguous(3, 1, UINT64_MAX, &start));
	uint64_t code = start + PMM_PAGE_SIZE;
	assert(!pmm_reserve_code(code + 1));
	assert(pmm_dma_pin_contiguous(code, 1));
	assert(!pmm_reserve_code(code));
	assert(pmm_dma_unpin_contiguous(code, 1));
	assert(pmm_reserve_code(code) && pmm_is_code(code));
	assert(!pmm_reserve_code(code) && !pmm_page_is_allocated(code));
	assert(!pmm_dma_pin_contiguous(start, 3));
	assert(!pmm_dma_unpin_contiguous(start, 1));
	assert(!pmm_free_page(code) && !pmm_free_contiguous(start, 3));
	assert(!notifications);
	assert(pmm_free_page(start) && pmm_free_page(code + PMM_PAGE_SIZE));
	assert(notifications == 2);
	uint64_t pair;
	assert(pmm_alloc_contiguous(2, 1, UINT64_MAX, &pair));
	assert(pmm_free_contiguous(pair, 2) && notifications == 3);
	for (size_t i = 1; i < PMM_CODE_FRAME_MAX; i++) {
		uint64_t frame;
		assert(pmm_alloc_page(&frame) && frame != code && pmm_reserve_code(frame));
	}
	uint64_t spare;
	assert(pmm_alloc_page(&spare) && !pmm_reserve_code(spare));
	assert(pmm_free_page(spare));
	assert(pmm_free_pages() == original - PMM_CODE_FRAME_MAX);
	puts("PCC frames: permanent reservation, DMA exclusion and range rollback passed");
	return 0;
}
