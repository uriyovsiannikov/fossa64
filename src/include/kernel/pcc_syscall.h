#ifndef KERNEL_PCC_SYSCALL_H
#define KERNEL_PCC_SYSCALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "abi/pcc.h"

struct pcc_syscalls {
	uint64_t allowed[4];
	uint64_t guarded[4];
	struct os_pcc_guard guards[OS_PCC_GUARD_LIMIT];
	size_t count;
	bool active;
};

static inline bool
pcc_syscall_allowed(const struct pcc_syscalls *policy, uint64_t number)
{
	return !policy->active || (number < 256 &&
	    (policy->allowed[number / 64] & (1ULL << (number % 64))));
}

static inline bool
pcc_syscall_guarded(const struct pcc_syscalls *policy, uint64_t number)
{
	return number < 256 && (policy->guarded[number / 64] & (1ULL << (number % 64)));
}

bool pcc_syscall_permits(const struct pcc_syscalls *policy, uint64_t number,
    const uint64_t arguments[OS_PCC_ARGUMENTS]);

/* One input accepted by the image and forbidden by the contract. */
struct pcc_counterexample {
	unsigned int number;
	uint64_t arguments[OS_PCC_ARGUMENTS];
};

/* A required policy needs an explicit proof on the main executable.
 * The optional witness describes a permission mismatch between active policies. */
bool pcc_syscall_refines(const struct pcc_syscalls *candidate,
    const struct pcc_syscalls *required, struct pcc_counterexample *witness);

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
