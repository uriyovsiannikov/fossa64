#include "kernel/pcc.h"

#define PCC_LIMIT 128U
#define RECORD_SIZE 8U

enum opcode { DROP, ACCEPT, SHORT, EQUAL };

struct instruction {
	uint8_t op, value;
	uint16_t argument;
	uint8_t target, rank;
	uint16_t minimum;
};

static struct instruction program[PCC_LIMIT];
static size_t count;
static uint64_t accepted, dropped;

static uint16_t
read16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* Each edge must preserve the successor's length invariant and strictly
 * decrease the supplied natural-number rank, including backward jumps. */
static bool
edge(size_t n, size_t next, unsigned int minimum, unsigned int rank)
{
	return next < n && program[next].minimum <= minimum &&
	    program[next].rank < rank;
}

static bool
check(size_t n, size_t pc)
{
	const struct instruction *i = &program[pc];
	unsigned int fallthrough = i->minimum;

	if (!i->rank || i->rank > n)
		return false;
	switch (i->op) {
	case DROP:
	case ACCEPT:
		return i->rank == 1 && !i->argument && !i->target && !i->value;
	case SHORT:
		if (i->value)
			return false;
		if (fallthrough < i->argument)
			fallthrough = i->argument;
		break;
	case EQUAL:
		if (i->argument >= i->minimum)
			return false;
		break;
	default:
		return false;
	}
	return edge(n, i->target, i->minimum, i->rank) &&
	    edge(n, pc + 1, fallthrough, i->rank);
}

bool
pcc_install(const void *image, size_t size)
{
	const uint8_t *p = image;
	if (count || !p || size < 4 + RECORD_SIZE ||
	    size > 4 + PCC_LIMIT * RECORD_SIZE || (size - 4) % RECORD_SIZE ||
	    p[0] != 'P' || p[1] != 'C' || p[2] != 'C' || p[3] != 1)
		return false;
	size_t n = (size - 4) / RECORD_SIZE;
	p += 4;
	for (size_t pc = 0; pc < n; pc++, p += RECORD_SIZE) {
		program[pc] = (struct instruction){
			.op = p[0], .value = p[1], .argument = read16(p + 2),
			.target = p[4], .rank = p[5], .minimum = read16(p + 6)
		};
	}
	if (program[0].minimum != 0)
		return false;
	for (size_t pc = 0; pc < n; pc++)
		if (!check(n, pc))
			return false;
	count = n;
	return true;
}

bool
pcc_active(void)
{
	return count != 0;
}

static bool
evaluate(const uint8_t *frame, size_t length)
{
	if (!frame)
		return false;
	size_t pc = 0;
	for (size_t fuel = count; fuel && pc < count; fuel--) {
		const struct instruction *i = &program[pc];
		switch (i->op) {
		case ACCEPT:
			return true;
		case SHORT:
			pc = length < i->argument ? i->target : pc + 1;
			break;
		case EQUAL:
			if (i->argument >= length)
				return false;
			pc = frame[i->argument] == i->value ? i->target : pc + 1;
			break;
		default:
			return false;
		}
	}
	return false;
}

bool
pcc_accept(const uint8_t *frame, size_t length)
{
	if (!count)
		return true;
	bool pass = evaluate(frame, length);
	__atomic_fetch_add(pass ? &accepted : &dropped, 1, __ATOMIC_RELAXED);
	return pass;
}

struct pcc_stats
pcc_snapshot(void)
{
	return (struct pcc_stats){
		.instructions = count,
		.max_steps = count ? program[0].rank : 0,
		.accepted = __atomic_load_n(&accepted, __ATOMIC_RELAXED),
		.dropped = __atomic_load_n(&dropped, __ATOMIC_RELAXED)
	};
}
