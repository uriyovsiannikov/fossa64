#include <assert.h>
#include <stdio.h>
#include "paging.h"

int
main(void)
{
	uint64_t large[512], small[512];
	const uint64_t base = 0x0000000180000000ULL;
	const uint64_t leaf = PTE_PRESENT | PTE_LARGE;
	assert(!direct_split_entries(leaf, 39, large));
	assert(!direct_split_entries(PTE_PRESENT, 30, large));
	assert(!direct_split_entries(PTE_LARGE, 21, large));
	assert(!direct_split_entries(leaf | (1ULL << 13), 21, small));
	assert(!direct_split_entries(leaf | (1ULL << 21), 30, large));

	for (unsigned int bits = 0; bits < 64; bits++) {
		uint64_t common = PTE_PRESENT | 0x160U | /* global, dirty, accessed */
		    (bits & 1 ? PTE_WRITE : 0) | (bits & 2 ? PTE_USER : 0) |
		    (bits & 4 ? PTE_NX : 0) | (bits & 8 ? PTE_PCD : 0) |
		    (bits & 16 ? PTE_PWT : 0);
		uint64_t huge = common | PTE_LARGE | (bits & 32 ? PTE_LARGE_PAT : 0);
		uint64_t flags = common | (bits & 32 ? PTE_SMALL_PAT : 0);
		assert(direct_split_entries(base | huge, 30, large));
		for (uint64_t i = 0; i < 512; i++) {
			uint64_t middle = base + (i << 21);
			assert(large[i] == (middle | huge));
			assert(direct_split_entries(large[i], 21, small));
			for (uint64_t j = 0; j < 512; j++)
				assert(small[j] == ((middle + (j << 12)) | flags));
		}
	}
	puts("PCC paging: 1 GiB and 2 MiB splits preserved addresses and flags");
	return 0;
}
