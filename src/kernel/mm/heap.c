#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "kernel/heap.h"
#include "heap_pool.h"
#include "kernel/pmm.h"
#include "kernel/log.h"
#include "kernel/scheduler.h"
#include "kernel/spinlock.h"
#include "kernel/vmm.h"

#define PAGE_SIZE 4096ULL
#define HEAP_MAGIC 0x4f5348454150424cULL
#define BLOCK_ALLOCATED 1ULL
#define BLOCK_MIN_SIZE 48ULL

struct heap_block {
	uint64_t size;
	uint64_t state;
};

// Only free blocks carry list links, in their unused payload.
struct free_links {
	struct heap_block *prev, *next;
};

static struct heap_block *bins[64];
static uint64_t nonempty;
static size_t free_bytes, arena_objects;
static struct malloc_usage usage[M_TYPE_COUNT];
static uint64_t heap_start;
static uint64_t heap_end;
static uintptr_t arena_limit;
static bool initialized;
static struct sleep_channel memory_wait;
static unsigned waiting;
static uint64_t object_frees;

// Called only after dropping the PMM lock, including on mapping rollback.
void
kheap_pages_available(void)
{
	if (__atomic_load_n(&waiting, __ATOMIC_SEQ_CST))
		thread_wakeup(&memory_wait);
}
static struct spinlock heap_lock = SPINLOCK_INITIALIZER;

static uint64_t *
footer(struct heap_block *block)
{
	return (uint64_t *)((uintptr_t)block + block->size - sizeof(uint64_t));
}

static void
set_block(struct heap_block *block, uint64_t size, uint64_t state)
{
	block->size = size;
	block->state = state;
	*footer(block) = size;
}

static struct heap_block *
next_block(struct heap_block *block)
{
	return (struct heap_block *)((uintptr_t)block + block->size);
}

static bool
valid_block(struct heap_block *block)
{
	uintptr_t addr = (uintptr_t)block;
	return addr >= heap_start && addr < heap_end && !(addr & 15) &&
	    block->size >= BLOCK_MIN_SIZE && !(block->size & 15) &&
	    block->size <= heap_end - addr && *footer(block) == block->size;
}

static struct heap_block *
previous_block(uintptr_t end)
{
	if (end == heap_start)
		return NULL;
	uint64_t size = *(uint64_t *)(end - sizeof(uint64_t));
	if (size < BLOCK_MIN_SIZE || size > end - heap_start)
		return NULL;
	struct heap_block *block = (struct heap_block *)(end - size);
	return valid_block(block) && block->size == size ? block : NULL;
}

static unsigned
size_bin(uint64_t size)
{
	return 63U - __builtin_clzll(size);
}

static struct free_links *
links(struct heap_block *block)
{
	return (struct free_links *)(block + 1);
}

static void
insert_free(struct heap_block *block)
{
	unsigned bin = size_bin(block->size);
	free_bytes += block->size;
	links(block)->prev = NULL;
	links(block)->next = bins[bin];
	if (bins[bin])
		links(bins[bin])->prev = block;
	bins[bin] = block;
	nonempty |= UINT64_C(1) << bin;
}

static void
remove_free(struct heap_block *block)
{
	unsigned bin = size_bin(block->size);
	struct free_links list = *links(block);
	free_bytes -= block->size;
	if (list.prev)
		links(list.prev)->next = list.next;
	else
		bins[bin] = list.next;
	if (list.next)
		links(list.next)->prev = list.prev;
	if (!bins[bin])
		nonempty &= ~(UINT64_C(1) << bin);
}

static struct heap_block *
find_free(uint64_t needed)
{
	uint64_t candidates = nonempty & (UINT64_MAX << size_bin(needed));
	while (candidates) {
		unsigned bin = __builtin_ctzll(candidates);
		for (struct heap_block *b = bins[bin]; b; b = links(b)->next)
			if (b->size >= needed)
				return b;
		candidates &= candidates - 1;
	}
	return NULL;
}

// Do not return a frame until the VMM has invalidated all CPU mappings.
bool
heap_release_page(uintptr_t address)
{
	uint64_t physical;
	if (!vmm_unmap_page(vmm_kernel_address_space(), address, &physical))
		return false;
	if (!pmm_free_page(physical)) {
		klog("panic: invalid kernel heap frame\n");
		kernel_halt();
	}
	return true;
}

// Only the free tail can shrink without leaving holes in the arena.
// Leave room for both boundary tags and links if the tail is unaligned.
static size_t
trim_locked(size_t keep)
{
	struct heap_block *tail = previous_block(heap_end);
	if (!tail || tail->state || tail->size <= keep)
		return 0;
	uint64_t bytes = (tail->size - keep) & ~(PAGE_SIZE - 1);
	if (bytes && bytes != tail->size && tail->size - bytes < BLOCK_MIN_SIZE)
		bytes -= PAGE_SIZE;
	if (!bytes)
		return 0;
	uint64_t remaining = tail->size;
	remove_free(tail);
	size_t count = 0;
	while (bytes && heap_release_page(heap_end - PAGE_SIZE)) {
		heap_end -= PAGE_SIZE;
		remaining -= PAGE_SIZE;
		bytes -= PAGE_SIZE;
		count++;
	}
	if (remaining) {
		set_block(tail, remaining, 0);
		insert_free(tail);
	}
	return count;
}

void
kheap_get_stats(struct kheap_stats *stats)
{
	uint64_t flags = spinlock_lock_irqsave(&heap_lock);
	*stats = (struct kheap_stats){
		.arena_pages = (heap_end - heap_start) / PAGE_SIZE,
		.arena_free_bytes = free_bytes,
		.live_objects = arena_objects
	};
	memcpy(stats->usage, usage, sizeof(usage));
	if (nonempty) {
		unsigned bin = 63U - __builtin_clzll(nonempty);
		for (struct heap_block *b = bins[bin]; b; b = links(b)->next)
			if (b->size > stats->largest_free_block)
				stats->largest_free_block = b->size;
	}
	spinlock_unlock_irqrestore(&heap_lock, flags);
	heap_pool_stats(stats);
}

size_t
kheap_trim(void)
{
	uint64_t flags = spinlock_lock_irqsave(&heap_lock);
	size_t count = trim_locked(0);
	spinlock_unlock_irqrestore(&heap_lock, flags);
	return count + heap_pool_trim();
}

static bool
grow_heap(uint64_t minimum, uint64_t *observed)
{
	uint64_t old_end = heap_end;
	uint64_t mapped = 0;
	struct heap_block *previous = previous_block(old_end);
	if (previous && !previous->state)
		minimum -= previous->size;
	uint64_t growth = (minimum + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

	// vmm_map_page serializes shared kernel page table updates and performs a
	// synchronous shootdown on every other online CPU
	if (minimum > UINT64_MAX - (PAGE_SIZE - 1) || growth < minimum ||
	    heap_end > arena_limit ||
	    growth > arena_limit - heap_end ||
	    (old_end != heap_start && previous == NULL))
		return false;
	// Avoid taking and returning the same partial set of frames across
	// concurrent waiters when the data pages alone exceed the budget.
	uint64_t available = pmm_free_pages();
	if (observed)
		*observed = available;
	if (growth / PAGE_SIZE > available)
		return false;
	while (mapped < growth) {
		uint64_t physical;

		if (!pmm_alloc_page(&physical)) {
			// The PMM ran dry after preflight. Count only the data
			// pages we are about to roll back as already available.
			if (observed)
				*observed = mapped / PAGE_SIZE;
			break;
		}
		if (!vmm_map_page(vmm_kernel_address_space(), old_end + mapped,
		    physical, VMM_WRITE)) {
			(void)pmm_free_page(physical);
			break;
		}
		mapped += PAGE_SIZE;
	}
	if (mapped != growth) {
		while (mapped != 0) {
			uint64_t physical;

			mapped -= PAGE_SIZE;
			if (vmm_unmap_page(vmm_kernel_address_space(), old_end + mapped,
			    &physical))
				(void)pmm_free_page(physical);
		}
		return false;
	}
	heap_end += growth;
	if (previous != NULL && previous->state == 0) {
		remove_free(previous);
		set_block(previous, previous->size + growth, 0);
	} else {
		previous = (struct heap_block *)(uintptr_t)old_end;
		set_block(previous, growth, 0);
	}
	insert_free(previous);
	return true;
}

static bool
kheap_init_locked(void)
{
	if (initialized || vmm_kernel_address_space() == NULL ||
	    vmm_heap_start() >= vmm_heap_end() ||
	    ((vmm_heap_start() | vmm_heap_end()) & (PAGE_SIZE - 1)))
		return false;
	heap_start = vmm_heap_start();
	heap_end = heap_start;
	arena_limit = heap_pool_init(heap_start, vmm_heap_end());
	initialized = true;
	return true;
}

bool
kheap_init(void)
{
	uint64_t flags = spinlock_lock_irqsave(&heap_lock);
	bool result = kheap_init_locked();

	spinlock_unlock_irqrestore(&heap_lock, flags);
	return result;
}

static void *
kheap_alloc_locked(size_t size, unsigned type, uint64_t *observed)
{
	uint64_t needed;
	struct heap_block *block;

	if (!initialized || size == 0 || size > UINT64_MAX -
	    (sizeof(struct heap_block) + sizeof(uint64_t) + 15ULL))
		return NULL;
	needed = ((uint64_t)size + sizeof(struct heap_block) + sizeof(uint64_t) + 15)
	    & ~15ULL;
	if (needed < BLOCK_MIN_SIZE)
		needed = BLOCK_MIN_SIZE;
	block = find_free(needed);
	if (!block) {
		if (!grow_heap(needed, observed))
			return NULL;
		block = previous_block(heap_end);
	}
	if (!block || !valid_block(block) || block->state || block->size < needed)
		return NULL;
	remove_free(block);
	uint64_t remainder = block->size - needed;
	if (remainder >= BLOCK_MIN_SIZE) {
		struct heap_block *tail = (struct heap_block *)((uintptr_t)block + needed);
		set_block(tail, remainder, 0);
		insert_free(tail);
	} else {
		needed = block->size;
	}
	arena_objects++;
	usage[type].objects++;
	usage[type].bytes += needed;
	set_block(block, needed, (HEAP_MAGIC ^ heap_type_tag(type)) | BLOCK_ALLOCATED);
	return block + 1;
}

static void *
alloc_nowait(size_t size, unsigned type, uint64_t *observed)
{
	if (!initialized || !size || size > arena_limit - heap_start)
		return NULL;
	for (unsigned attempt = 0; attempt < 2; attempt++) {
		if (size <= HEAP_POOL_MAX) {
			void *slot = heap_pool_alloc(size, type);
			if (slot)
				return slot;
		}
		uint64_t flags = spinlock_lock_irqsave(&heap_lock);
		void *result = kheap_alloc_locked(size, type, observed);
		spinlock_unlock_irqrestore(&heap_lock, flags);
		if (result || attempt || !kheap_trim())
			return result;
		// Never drain another CPU's spare pages under an allocator lock.
	}
	return NULL;
}

static bool
kheap_free_locked(void *allocation, unsigned type)
{
	struct heap_block *block;
	uint64_t block_address;

	if (!initialized || allocation == NULL)
		return false;
	block_address = (uintptr_t)allocation - sizeof(*block);
	if ((uintptr_t)allocation < sizeof(*block) || block_address < heap_start ||
	    block_address >= heap_end ||
	    (block_address & (sizeof(uint64_t) - 1)) != 0)
		return false;
	block = (struct heap_block *)(uintptr_t)block_address;
	if (!valid_block(block) || block->state != ((HEAP_MAGIC ^ heap_type_tag(type)) | BLOCK_ALLOCATED))
		return false;
	struct heap_block *prev = previous_block(block_address);
	struct heap_block *next = next_block(block);
	if ((block_address != heap_start && !prev) ||
	    ((uintptr_t)next != heap_end && !valid_block(next)))
		return false;
	uint64_t size = block->size;
	if ((uintptr_t)next < heap_end && !next->state) {
		remove_free(next);
		size += next->size;
	}
	if (prev && !prev->state) {
		remove_free(prev);
		size += prev->size;
		block->state = 0;
		block = prev;
	}
	arena_objects--;
	usage[type].objects--;
	usage[type].bytes -= ((struct heap_block *)block_address)->size;
	set_block(block, size, 0);
	insert_free(block);
	if ((uintptr_t)next_block(block) == heap_end && size >= 16 * PAGE_SIZE)
		(void)trim_locked(4 * PAGE_SIZE);
	return true;
}

bool
kfree(void *allocation, enum malloc_type type)
{
	if ((unsigned)type >= M_TYPE_COUNT)
		return false;
	uintptr_t ptr = (uintptr_t)allocation;
	if (!initialized || !ptr || ptr >= vmm_heap_end() || (ptr & 15))
		return false;
	bool result;
	if (ptr >= arena_limit) {
		result = heap_pool_free(ptr, type);
	} else {
		uint64_t flags = spinlock_lock_irqsave(&heap_lock);
		result = kheap_free_locked(allocation, type);
		spinlock_unlock_irqrestore(&heap_lock, flags);
	}
	if (result && __atomic_load_n(&waiting, __ATOMIC_SEQ_CST)) {
		__atomic_add_fetch(&object_frees, 1, __ATOMIC_RELEASE);
		thread_wakeup(&memory_wait);
	}
	return result;
}

void *
kmalloc(size_t size, enum malloc_type type, unsigned flags)
{
	unsigned mode = flags & ~M_ZERO;
	if ((unsigned)type >= M_TYPE_COUNT || (mode != M_NOWAIT && mode != M_WAITOK))
		return NULL;
	if (mode == M_WAITOK) {
		if (!initialized || !size || !thread_can_sleep() ||
		    size > arena_limit - heap_start ||
		    size > UINT64_MAX - sizeof(struct heap_block) - sizeof(uint64_t) - 15)
			return NULL;
		size_t bytes = (size + sizeof(struct heap_block) + sizeof(uint64_t) + 15) & ~15ULL;
		if (bytes > arena_limit - heap_start || bytes > pmm_usable_pages() * PAGE_SIZE)
			return NULL;
	}
	void *ptr = alloc_nowait(size, type, NULL);
	if (!ptr && mode == M_WAITOK) {
		// Publish interest before rechecking. A free either makes the
		// retry succeed or changes the generation before we can sleep.
		__atomic_add_fetch(&waiting, 1, __ATOMIC_SEQ_CST);
		for (;;) {
			uint64_t frees = __atomic_load_n(&object_frees, __ATOMIC_ACQUIRE);
			// Sample at the failed PMM check, not before entering
			// the arena. Other CPUs can consume and return frames.
			uint64_t frames = UINT64_MAX;
			ptr = alloc_nowait(size, type, &frames);
			if (ptr)
				break;
			// A failed growth may return its own frames. Sample the
			// channel after rollback, then check for actual progress.
			uint64_t seq = thread_sleep_snapshot(&memory_wait);
			if (__atomic_load_n(&object_frees, __ATOMIC_ACQUIRE) != frees ||
			    pmm_free_pages() > frames)
				continue;
			if (!thread_sleep(&memory_wait, seq))
				break;
		}
		__atomic_sub_fetch(&waiting, 1, __ATOMIC_SEQ_CST);
	}
	if (ptr && (flags & M_ZERO))
		memset(ptr, 0, size);
	return ptr;
}

void *
kheap_alloc(size_t size)
{
	return kmalloc(size, M_TEMP, M_NOWAIT);
}

bool
kheap_free(void *allocation)
{
	return kfree(allocation, M_TEMP);
}
