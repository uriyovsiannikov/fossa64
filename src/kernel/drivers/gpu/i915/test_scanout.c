// SPDX-License-Identifier: BSD-2-Clause
/* Use the kernel's shm_object implementation with non-contiguous test RAM. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "kernel/dma.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/pmm.h"
#include "kernel/vmm.h"
#include "scanout.h"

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

int main(void)
{
	test_alloc();
	return 0;
}
