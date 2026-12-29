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

/* Both inputs may alias the destination. Failure preserves the destination. */
bool pcc_syscall_intersect(struct pcc_syscalls *out, const struct pcc_syscalls *a,
    const struct pcc_syscalls *b);

/* The caller owns an unpublished or single-threaded process group.
 * A failed install leaves the old restrictions intact. */
bool pcc_syscall_restrict(struct pcc_syscalls *policy, const void *image, size_t size);

/* Accumulate PT_NOTE segments from one executable in a fresh policy. */
bool pcc_syscall_notes(struct pcc_syscalls *policy, const uint8_t *data,
    size_t size, uint64_t align);

#endif
