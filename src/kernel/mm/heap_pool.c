// Fixed-size object pools. Each CPU owns a virtual range, so a remote
// free can find the owner's lock before touching possibly unmapped memory.
#include "heap_pool.h"
#include "kernel/heap.h"
#include "kernel/pmm.h"
#include "kernel/smp.h"
#include "kernel/spinlock.h"
#include "kernel/vmm.h"

#define PAGE PMM_PAGE_SIZE
#define MAP_WORDS 64U
#define GUARD UINT64_C(0x706f6f6c736c6f74)

// Strides include an eight-byte trailer. Slot addresses are 16-byte aligned.
static const uint16_t strides[] = {
	32, 48, 64, 80, 96, 112, 144, 176, 208, 272, 336, 400, 528, 672, 784, 1040
};
#define CLASSES (sizeof(strides) / sizeof(strides[0]))

struct slab {
	struct slab *next, *prev;
	uint64_t available[2];
	uint32_t zone, used;
};
#define HEADER ((sizeof(struct slab) + 15U) & ~15U)
_Static_assert((PAGE - HEADER) / 32 <= 128, "slot bitmap capacity");

struct pool {
	struct slab *partial;
	struct slab *spare;
};

struct cpu_pools {
	_Alignas(64) struct spinlock lock;
	uint64_t vacant[MAP_WORDS];
	uint64_t nonfull;
	size_t pages, objects;
	struct malloc_usage usage[M_TYPE_COUNT];
	struct pool zones[CLASSES];
};

static struct cpu_pools owners[SMP_MAX_CPUS];
static uintptr_t base;
static unsigned span_shift;

uintptr_t
heap_pool_init(uintptr_t start, uintptr_t end)
{
	// Reserve virtual addresses only, capped at 16 MiB per CPU. Always
	// leave at least half the heap range available to the general arena.
	uint64_t pages = (end - start) / PAGE / (2 * SMP_MAX_CPUS);
	if (!pages)
		return end;
	if (pages > MAP_WORDS * 64)
		pages = MAP_WORDS * 64;
	pages = UINT64_C(1) << (63U - __builtin_clzll(pages));
	span_shift = __builtin_ctzll(pages * PAGE);
	base = end - SMP_MAX_CPUS * pages * PAGE;
	for (unsigned i = 0; i < SMP_MAX_CPUS; i++) {
		for (unsigned j = 0; j * 64 < pages; j++) {
			owners[i].vacant[j] = pages < 64 ? (UINT64_C(1) << pages) - 1 : UINT64_MAX;
			owners[i].nonfull |= UINT64_C(1) << j;
		}
	}
	return base;
}

static struct slab *
new_slab(struct cpu_pools *owner, unsigned zone)
{
	if (!owner->nonfull)
		return NULL;
	unsigned word = __builtin_ctzll(owner->nonfull);
	unsigned bit = __builtin_ctzll(owner->vacant[word]);
	uintptr_t address = base + ((uintptr_t)(owner - owners) << span_shift) +
	    (word * 64 + bit) * PAGE;
	uint64_t physical;
	if (!pmm_alloc_page(&physical))
		return NULL;
	if (!vmm_map_page(vmm_kernel_address_space(), address, physical, VMM_WRITE)) {
		(void)pmm_free_page(physical);
		return NULL;
	}
	owner->pages++;
	owner->vacant[word] &= ~(UINT64_C(1) << bit);
	if (!owner->vacant[word])
		owner->nonfull &= ~(UINT64_C(1) << word);
	unsigned slots = (PAGE - HEADER) / strides[zone];
	struct slab *s = (struct slab *)address;
	*s = (struct slab){ .zone = zone };
	for (unsigned i = 0; i < slots; i++)
		s->available[i / 64] |= UINT64_C(1) << (i % 64);
	return s;
}

static unsigned
page_index(uintptr_t address)
{
	return ((address - base) & ((UINT64_C(1) << span_shift) - 1)) / PAGE;
}

static bool
release_slab(struct cpu_pools *owner, struct slab *s)
{
	unsigned page = page_index((uintptr_t)s);
	if (!heap_release_page((uintptr_t)s))
		return false;
	owner->pages--;
	owner->vacant[page / 64] |= UINT64_C(1) << (page % 64);
	owner->nonfull |= UINT64_C(1) << (page / 64);
	return true;
}

static void
link_partial(struct pool *pool, struct slab *s)
{
	s->prev = NULL;
	s->next = pool->partial;
	if (s->next)
		s->next->prev = s;
	pool->partial = s;
}

static void
unlink_partial(struct pool *pool, struct slab *s)
{
	if (s->next)
		s->next->prev = s->prev;
	if (s->prev)
		s->prev->next = s->next;
	else
		pool->partial = s->next;
}

static uint64_t *
trailer(uintptr_t ptr, unsigned stride)
{
	return (uint64_t *)(ptr + stride - sizeof(uint64_t));
}

void *
heap_pool_alloc(size_t size, unsigned type)
{
	if (!base)
		return NULL;
	unsigned zone = 0;
	while (zone < CLASSES && strides[zone] < size + sizeof(uint64_t))
		zone++;
	if (zone == CLASSES)
		return NULL;
	const struct smp_cpu *cpu = smp_current_cpu();
	struct cpu_pools *owner = &owners[cpu ? cpu->logical_id : 0];
	uint64_t flags = spinlock_lock_irqsave(&owner->lock);
	struct pool *pool = &owner->zones[zone];
	struct slab *s = pool->partial;
	if (!s) {
		s = pool->spare;
		pool->spare = NULL;
		if (!s)
			s = new_slab(owner, zone);
		if (!s) {
			spinlock_unlock_irqrestore(&owner->lock, flags);
			return NULL;
		}
		link_partial(pool, s);
	}
	unsigned word = !s->available[0];
	unsigned bit = __builtin_ctzll(s->available[word]);
	s->available[word] &= ~(UINT64_C(1) << bit);
	owner->objects++;
	owner->usage[type].objects++;
	owner->usage[type].bytes += strides[zone];
	s->used++;
	if (!(s->available[0] | s->available[1]))
		unlink_partial(pool, s);
	uintptr_t ptr = (uintptr_t)s + HEADER + (word * 64 + bit) * strides[zone];
	*trailer(ptr, strides[zone]) = GUARD ^ ptr ^ heap_type_tag(type);
	spinlock_unlock_irqrestore(&owner->lock, flags);
	return (void *)ptr;
}

bool
heap_pool_free(uintptr_t ptr, unsigned type)
{
	unsigned cpu = (ptr - base) >> span_shift;
	struct cpu_pools *owner = &owners[cpu];
	uint64_t flags = spinlock_lock_irqsave(&owner->lock);
	unsigned page = page_index(ptr);
	bool ok = false;
	if (owner->vacant[page / 64] & (UINT64_C(1) << (page % 64)))
		goto out;
	struct slab *s = (struct slab *)(ptr & ~(PAGE - 1));
	unsigned offset = ptr % PAGE;
	if (s->zone >= CLASSES || !s->used || offset < HEADER)
		goto out;
	unsigned stride = strides[s->zone];
	unsigned slot = (offset - HEADER) / stride;
	if ((offset - HEADER) % stride || slot >= (PAGE - HEADER) / stride)
		goto out;
	uint64_t mask = UINT64_C(1) << (slot % 64);
	if ((s->available[slot / 64] & mask) || *trailer(ptr, stride) != (GUARD ^ ptr ^ heap_type_tag(type)))
		goto out;
	struct pool *pool = &owner->zones[s->zone];
	if (!(s->available[0] | s->available[1]))
		link_partial(pool, s);
	s->available[slot / 64] |= mask;
	owner->objects--;
	owner->usage[type].objects--;
	owner->usage[type].bytes -= stride;
	if (!--s->used) {
		unlink_partial(pool, s);
		if (!pool->spare)
			pool->spare = s;
		else if (!release_slab(owner, s))
			link_partial(pool, s);
	}
	ok = true;
out:
	spinlock_unlock_irqrestore(&owner->lock, flags);
	return ok;
}

void
heap_pool_stats(struct kheap_stats *stats)
{
	for (unsigned i = 0; i < SMP_MAX_CPUS; i++) {
		struct cpu_pools *owner = &owners[i];
		uint64_t flags = spinlock_lock_irqsave(&owner->lock);
		stats->pool_pages += owner->pages;
		stats->live_objects += owner->objects;
		for (unsigned t = 0; t < M_TYPE_COUNT; t++) {
			stats->usage[t].objects += owner->usage[t].objects;
			stats->usage[t].bytes += owner->usage[t].bytes;
		}
		for (unsigned z = 0; z < CLASSES; z++)
			stats->spare_pages += owner->zones[z].spare != NULL;
		spinlock_unlock_irqrestore(&owner->lock, flags);
	}
}

size_t
heap_pool_trim(void)
{
	size_t released = 0;
	for (unsigned i = 0; i < SMP_MAX_CPUS; i++) {
		struct cpu_pools *owner = &owners[i];
		uint64_t flags = spinlock_lock_irqsave(&owner->lock);
		for (unsigned z = 0; z < CLASSES; z++) {
			struct pool *pool = &owner->zones[z];
			if (pool->spare && release_slab(owner, pool->spare)) {
				pool->spare = NULL;
				released++;
			}
		}
		spinlock_unlock_irqrestore(&owner->lock, flags);
	}
	return released;
}
