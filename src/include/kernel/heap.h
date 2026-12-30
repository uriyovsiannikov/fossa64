#ifndef KERNEL_HEAP_H
#define KERNEL_HEAP_H

#include <stdbool.h>
#include <stddef.h>

// Arena byte counts include block headers and footers. Per-CPU pools
// are sampled independently so the snapshot never nests allocator locks.
struct kheap_stats {
	size_t arena_pages, arena_free_bytes, largest_free_block;
	size_t pool_pages, spare_pages, live_objects;
};

void kheap_get_stats(struct kheap_stats *stats);
bool kheap_init(void);
void *kheap_alloc(size_t size);
bool kheap_free(void *allocation);
// Release idle pages to the PMM. Returns the number of frames released.
size_t kheap_trim(void);

#endif
