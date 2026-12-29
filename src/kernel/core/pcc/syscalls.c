#include "abi/syscall.h"
#include "kernel/pcc_program.h"
#include "kernel/pcc_syscall.h"

#define OS_SYSCALL(name, number) _Static_assert((number) < 256, "PSC v1 syscall range");
#include "abi/syscall_list.h"
#undef OS_SYSCALL

struct constraints {
	uint64_t clear[OS_PCC_ARGUMENTS];
	uint64_t set[OS_PCC_ARGUMENTS];
};

/* Collect all conditions for one number before consuming table space.
 * Contradictory conditions are equivalent to denying the entire call. */
static bool
append(struct pcc_syscalls *next, unsigned int id, const struct constraints *c)
{
	for (size_t arg = 0; arg < OS_PCC_ARGUMENTS; arg++)
		if (c->clear[arg] & c->set[arg])
			return true;
	for (size_t arg = 0; arg < OS_PCC_ARGUMENTS; arg++) {
		uint64_t mask = c->clear[arg] | c->set[arg];
		if (!mask)
			continue;
		if (next->count == OS_PCC_GUARD_LIMIT)
			return false;
		next->guards[next->count++] = (struct os_pcc_guard){
			.number = id, .argument = arg, .mask = mask, .expected = c->set[arg]
		};
		next->guarded[id / 64] |= 1ULL << (id % 64);
	}
	next->allowed[id / 64] |= 1ULL << (id % 64);
	return true;
}

static void
collect(struct constraints *c, const struct pcc_syscalls *p, unsigned int id)
{
	for (size_t i = 0; i < p->count; i++) {
		const struct os_pcc_guard *g = &p->guards[i];
		if (g->number == id) {
			c->clear[g->argument] |= g->mask & ~g->expected;
			c->set[g->argument] |= g->expected;
		}
	}
}

bool
pcc_syscall_permits(const struct pcc_syscalls *policy, uint64_t number,
    const uint64_t arguments[OS_PCC_ARGUMENTS])
{
	if (!pcc_syscall_allowed(policy, number))
		return false;
	if (!pcc_syscall_guarded(policy, number))
		return true;
	for (size_t i = 0; i < policy->count; i++) {
		const struct os_pcc_guard *g = &policy->guards[i];
		if (g->number == number &&
		    (!arguments || (arguments[g->argument] & g->mask) != g->expected))
			return false;
	}
	return true;
}

bool
pcc_syscall_intersect(struct pcc_syscalls *out, const struct pcc_syscalls *a,
    const struct pcc_syscalls *b)
{
	if (!out || !a || !b)
		return false;
	if (!a->active || !b->active) {
		*out = a->active ? *a : *b;
		return true;
	}
	struct pcc_syscalls next = {.active = true};
	for (unsigned int id = 0; id < 256; id++) {
		if (!pcc_syscall_allowed(a, id) || !pcc_syscall_allowed(b, id))
			continue;
		if (!pcc_syscall_guarded(a, id) && !pcc_syscall_guarded(b, id)) {
			next.allowed[id / 64] |= 1ULL << (id % 64);
			continue;
		}
		struct constraints c = {0};
		collect(&c, a, id);
		collect(&c, b, id);
		if (!append(&next, id, &c))
			return false;
	}
	*out = next;
	return true;
}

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
		if (pcc_evaluate(&program, &id, 1))
			next.allowed[nr / 64] |= 1ULL << (nr % 64);
	}
	if (!pcc_syscall_allowed(&next, SYSCALL_EXIT) ||
	    !pcc_syscall_allowed(&next, SYSCALL_EXIT_GROUP) ||
	    !pcc_syscall_allowed(&next, SYSCALL_SIGRETURN))
		return false;
	return pcc_syscall_intersect(policy, policy, &next);
}
