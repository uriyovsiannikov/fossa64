#ifndef KERNEL_MM_PAGING_H
#define KERNEL_MM_PAGING_H

#include <stdbool.h>
#include <stdint.h>

#define PTE_PRESENT 0x001ULL
#define PTE_WRITE 0x002ULL
#define PTE_USER 0x004ULL
#define PTE_PWT 0x008ULL
#define PTE_PCD 0x010ULL
#define PTE_LARGE 0x080ULL
#define PTE_SHARED 0x200ULL
#define PTE_PRIVATE 0x400ULL
#define PTE_TEXT 0x800ULL /* immutable cache frame in a private mapping */
#define PTE_NX (1ULL << 63)
#define PTE_ADDRESS 0x000ffffffffff000ULL
#define PTE_LARGE_PAT (1ULL << 12)
#define PTE_SMALL_PAT (1ULL << 7)

/* Expand one 1 GiB or 2 MiB leaf without changing any translation.
 * The PAT selector moves from bit 12 to bit 7 only on the last split.
 * All neighboring leaves keep the original permissions and cache type. */
static inline bool
direct_split_entries(uint64_t huge, unsigned int shift, uint64_t entries[512])
{
	if ((shift != 30 && shift != 21) ||
	    (huge & (PTE_PRESENT | PTE_LARGE)) != (PTE_PRESENT | PTE_LARGE))
		return false;
	uint64_t base = huge & PTE_ADDRESS & ~PTE_LARGE_PAT;
	if (base & ((1ULL << shift) - 1))
		return false;
	uint64_t flags = huge & ~PTE_ADDRESS;
	if (shift == 30)
		flags |= huge & PTE_LARGE_PAT;
	else {
		flags &= ~PTE_LARGE;
		if (huge & PTE_LARGE_PAT)
			flags |= PTE_SMALL_PAT;
	}
	for (uint64_t i = 0; i < 512; i++)
		entries[i] = (base + (i << (shift - 9))) | flags;
	return true;
}

#endif
