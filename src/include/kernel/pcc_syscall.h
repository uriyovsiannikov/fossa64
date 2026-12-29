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

/* The caller owns an unpublished or single-threaded process group.
 * A failed install leaves the old restrictions intact. */
bool pcc_syscall_restrict(struct pcc_syscalls *policy, const void *image, size_t size);

#endif
