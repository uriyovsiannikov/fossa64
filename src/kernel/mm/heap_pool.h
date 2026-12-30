#ifndef MM_HEAP_POOL_H
#define MM_HEAP_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HEAP_POOL_MAX 1024U
uintptr_t heap_pool_init(uintptr_t start, uintptr_t end);
void *heap_pool_alloc(size_t size);
bool heap_pool_free(uintptr_t ptr);
size_t heap_pool_trim(void);
struct kheap_stats;
void heap_pool_stats(struct kheap_stats *stats);
bool heap_release_page(uintptr_t address);

#endif
