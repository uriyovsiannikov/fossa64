#include "abi/syscall.h"
#include "kernel/pcc_program.h"
#include "kernel/pcc_syscall.h"

#define OS_SYSCALL(name, number) _Static_assert((number) < 256, "PSC v1 syscall range");
#include "abi/syscall_list.h"
#undef OS_SYSCALL

bool
pcc_syscall_restrict(struct pcc_syscalls *policy, const void *image, size_t size)
{
	struct pcc_program program;
	struct pcc_syscalls next = {.active = true};
	if (!policy || !pcc_verify_syscalls(&program, image, size))
		return false;

	/* Exhaust the entire input domain once. Dispatch then needs a single
	 * bit test and never reads the proof or executes user-provided code. */
	for (unsigned int nr = 0; nr < 256; nr++) {
		uint8_t id = (uint8_t)nr;
		if (pcc_syscall_allowed(policy, nr) && pcc_evaluate(&program, &id, 1))
			next.allowed[nr / 64] |= 1ULL << (nr % 64);
	}
	if (!pcc_syscall_allowed(&next, SYSCALL_EXIT) ||
	    !pcc_syscall_allowed(&next, SYSCALL_EXIT_GROUP) ||
	    !pcc_syscall_allowed(&next, SYSCALL_SIGRETURN))
		return false;
	*policy = next;
	return true;
}
