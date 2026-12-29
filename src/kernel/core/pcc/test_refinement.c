/* Check the exact implication test against exhaustive concrete execution. */
#include <assert.h>
#include <stdio.h>
#include "kernel/pcc_syscall.h"

static const uint64_t bits[] = {1, 1ULL << 7, 1ULL << 32, 1ULL << 63};

/* Each of the four bits can be free, fixed to zero, or fixed to one.
 * Code 81 forbids the entire syscall. */
static struct pcc_syscalls
example(unsigned int nr, unsigned int arg, unsigned int code)
{
	struct pcc_syscalls p = {.active = true};
	if (code == 81)
		return p;
	p.allowed[nr / 64] = 1ULL << (nr % 64);
	if (code) {
		p.guarded[nr / 64] = p.allowed[nr / 64];
		p.count = 1;
		struct os_pcc_guard *g = &p.guards[0];
		g->number = nr;
		g->argument = arg;
		for (size_t i = 0; i < 4; i++, code /= 3) {
			if (code % 3)
				g->mask |= bits[i];
			if (code % 3 == 2)
				g->expected |= bits[i];
		}
	}
	return p;
}

static void
compare(unsigned int nr, unsigned int arg, unsigned int a, unsigned int b)
{
	struct pcc_syscalls image = example(nr, arg, a);
	struct pcc_syscalls contract = example(nr, arg, b);
	bool subset = true;
	for (unsigned int value = 0; value < 16; value++) {
		uint64_t args[OS_PCC_ARGUMENTS] = {0};
		for (unsigned int i = 0; i < 4; i++)
			if (value & (1U << i))
				args[arg] |= bits[i];
		if (pcc_syscall_permits(&image, nr, args) &&
		    !pcc_syscall_permits(&contract, nr, args))
			subset = false;
	}
	struct pcc_counterexample witness;
	assert(pcc_syscall_refines(&image, &contract, &witness) == subset);
	assert(pcc_syscall_refines(&image, &contract, NULL) == subset);
	if (!subset) {
		assert(witness.number == nr);
		assert(pcc_syscall_permits(&image, nr, witness.arguments));
		assert(!pcc_syscall_permits(&contract, nr, witness.arguments));
	}
	struct pcc_syscalls merged;
	assert(pcc_syscall_intersect(&merged, &image, &contract));
	assert(pcc_syscall_refines(&merged, &contract, NULL));
	assert(pcc_syscall_refines(&merged, &image, NULL));
	assert(pcc_syscall_refines(&image, &merged, NULL) == subset);
}

int
main(void)
{
	const unsigned int ids[OS_PCC_ARGUMENTS] = {0, 63, 64, 127, 128, 255};
	struct pcc_syscalls absent = {0}, explicit = example(0, 0, 0);
	assert(pcc_syscall_refines(&absent, &absent, NULL));
	assert(pcc_syscall_refines(&explicit, &absent, NULL));
	assert(!pcc_syscall_refines(&absent, &explicit, NULL));
	assert(!pcc_syscall_refines(NULL, &explicit, NULL));
	assert(!pcc_syscall_refines(&explicit, NULL, NULL));
	for (unsigned int i = 0; i < OS_PCC_ARGUMENTS; i++)
		for (unsigned int a = 0; a <= 81; a++)
			for (unsigned int b = 0; b <= 81; b++)
				compare(ids[i], i, a, b);
	puts("PSC refinement: 40344 policy pairs, counterexamples and intersections passed");
}
