#include "abi/syscall.h"
#include "kernel/pcc_program.h"
#include "kernel/pcc_syscall.h"

#define OS_SYSCALL(name, number) _Static_assert((number) < 256, "PSC syscall range");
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
pcc_syscall_refines(const struct pcc_syscalls *candidate,
    const struct pcc_syscalls *required, struct pcc_counterexample *witness)
{
	if (!candidate || !required)
		return false;
	if (!required->active)
		return true;
	if (!candidate->active)
		return false;
	for (unsigned int nr = 0; nr < 256; nr++) {
		if (!pcc_syscall_allowed(candidate, nr))
			continue;
		bool allowed = pcc_syscall_allowed(required, nr);
		if (allowed && !pcc_syscall_guarded(required, nr))
			continue;
		struct constraints have = {0}, need = {0};
		collect(&have, candidate, nr);
		collect(&need, required, nr);
		/* Every bit fixed by the contract must be fixed to the same
		 * value by the candidate. A free bit can be chosen either way.
		 * Start with all free bits zero, then set any missing clear bit
		 * to produce one concrete counterexample. */
		for (size_t arg = 0; arg < OS_PCC_ARGUMENTS; arg++) {
			uint64_t missing_clear = need.clear[arg] & ~have.clear[arg];
			uint64_t missing_set = need.set[arg] & ~have.set[arg];
			if (allowed && !missing_clear && !missing_set)
				continue;
			if (witness) {
				witness->number = nr;
				for (size_t i = 0; i < OS_PCC_ARGUMENTS; i++)
					witness->arguments[i] = have.set[i];
				witness->arguments[arg] |= missing_clear;
			}
			return false;
		}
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

/* For a fixed number all ordinary branches are known. Every argument
 * predicate's failure edge ends immediately in drop, so the remaining
 * conditions on the only possible accepting path form a conjunction. */
static bool
specialize(struct pcc_syscalls *next, const struct pcc_program *program, unsigned int id)
{
	struct constraints c = {0};
	size_t pc = 0;
	for (size_t fuel = program->code[0].rank; fuel && pc < program->count; fuel--) {
		const struct pcc_instruction *i = &program->code[pc];
		switch (i->op) {
		case PCC_DROP:
			return true;
		case PCC_ACCEPT:
			return append(next, id, &c);
		case PCC_SHORT:
			pc = OS_PCC_INPUT_SIZE < i->argument ? i->target : pc + 1;
			break;
		case PCC_EQUAL:
			pc = id == i->value ? i->target : pc + 1;
			break;
		case PCC_CLEAR:
		case PCC_SET: {
			unsigned int byte = i->argument - 1U;
			uint64_t *bits = i->op == PCC_CLEAR ? c.clear : c.set;
			bits[byte / 8] |= (uint64_t)i->value << ((byte % 8) * 8);
			pc++;
			break;
		}
		default:
			return false;
		}
	}
	return false;
}

bool
pcc_syscall_restrict(struct pcc_syscalls *policy, const void *image, size_t size)
{
	struct pcc_program program;
	struct pcc_syscalls next = {.active = true};
	if (!policy || !pcc_verify_syscalls(&program, image, size))
		return false;

	/* Exhaust the number domain once. Dispatch never executes bytecode. */
	for (unsigned int nr = 0; nr < 256; nr++) {
		uint8_t id = (uint8_t)nr;
		if (program.arguments) {
			if (!specialize(&next, &program, nr))
				return false;
		} else if (pcc_evaluate(&program, &id, 1))
			next.allowed[nr / 64] |= 1ULL << (nr % 64);
	}
	/* A mandatory route must be available for every argument tuple. */
	if (!pcc_syscall_permits(&next, SYSCALL_EXIT, NULL) ||
	    !pcc_syscall_permits(&next, SYSCALL_EXIT_GROUP, NULL) ||
	    !pcc_syscall_permits(&next, SYSCALL_SIGRETURN, NULL))
		return false;
	return pcc_syscall_intersect(policy, policy, &next);
}
