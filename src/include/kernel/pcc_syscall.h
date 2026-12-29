#ifndef KERNEL_PCC_SYSCALL_H
#define KERNEL_PCC_SYSCALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct pcc_syscalls {
	uint64_t allowed[4];
	bool active;
};

static inline bool
pcc_syscall_allowed(const struct pcc_syscalls *policy, uint64_t number)
{
	return !policy->active || (number < 256 &&
	    (policy->allowed[number / 64] & (1ULL << (number % 64))));
}

static inline struct pcc_syscalls
pcc_syscall_intersect(struct pcc_syscalls inherited, const struct pcc_syscalls *image)
{
	if (!inherited.active)
		return *image;
	if (image->active)
		for (size_t i = 0; i < 4; i++)
			inherited.allowed[i] &= image->allowed[i];
	return inherited;
}

/* The caller owns an unpublished or single-threaded process group.
 * A failed install leaves the old restrictions intact. */
bool pcc_syscall_restrict(struct pcc_syscalls *policy, const void *image, size_t size);

/* Accumulate PT_NOTE segments from one executable in a fresh policy. */
bool pcc_syscall_notes(struct pcc_syscalls *policy, const uint8_t *data,
    size_t size, uint64_t align);

#endif
