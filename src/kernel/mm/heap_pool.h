#ifndef MM_HEAP_POOL_H
#define MM_HEAP_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Mix the caller's type into existing tags without enlarging slots.
static inline uint64_t
heap_type_tag(unsigned type)
{
	return UINT64_C(0x9e3779b97f4a7c16) * type;
}

#define HEAP_POOL_MAX 1024U
uintptr_t heap_pool_init(uintptr_t start, uintptr_t end);
void *heap_pool_alloc(size_t size, unsigned type);
bool heap_pool_free(uintptr_t ptr, unsigned type);
size_t heap_pool_trim(void);
struct kheap_stats;
void heap_pool_stats(struct kheap_stats *stats);
bool heap_release_page(uintptr_t address);

#endif
