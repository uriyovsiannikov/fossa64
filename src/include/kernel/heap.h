#ifndef KERNEL_HEAP_H
#define KERNEL_HEAP_H

#include <stdbool.h>
#include <stddef.h>

enum malloc_type {
	M_TEMP, M_PIPE, M_SOCKET, M_TTY, M_RAMFS, M_THREAD, M_TYPE_COUNT
};

#define M_NOWAIT 0x01U
#define M_ZERO   0x02U
// Non-bootstrap kernel threads only, with interrupts enabled and no locks held.
#define M_WAITOK 0x04U

void *kmalloc(size_t size, enum malloc_type type, unsigned flags);
bool kfree(void *ptr, enum malloc_type type);

// Arena byte counts include block headers and footers. Per-CPU pools
// are sampled independently so the snapshot never nests allocator locks.
struct malloc_usage {
	size_t objects, bytes;
};

struct kheap_stats {
	struct malloc_usage usage[M_TYPE_COUNT];
	size_t arena_pages, arena_free_bytes, largest_free_block;
	size_t pool_pages, spare_pages, live_objects;
};

void kheap_get_stats(struct kheap_stats *stats);
bool kheap_init(void);
void *kheap_alloc(size_t size);
bool kheap_free(void *allocation);
// Release idle pages to the PMM. Returns the number of frames released.
size_t kheap_trim(void);
// PMM notification after successful frame release.
void kheap_pages_available(void);

#endif
