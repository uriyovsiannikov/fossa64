#include "kernel/pcc_program.h"

static uint16_t
read16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* Each edge must preserve the successor's length invariant and strictly
 * decrease the supplied natural-number rank, including backward jumps. */
static bool
edge(const struct pcc_instruction *program, size_t n, size_t next,
    unsigned int minimum, unsigned int rank)
{
	return next < n && program[next].minimum <= minimum &&
	    program[next].rank < rank;
}

/* Version 2 partitions the high byte into 08/other and the low byte into
 * 00/06/other. Before either byte exists it may take any value. Each bit
 * represents one pair, in high-major order. Successor claims must cover
 * every class still possible on their incoming edge. Called only after
 * structural verification has established valid successor indices. */
#define ALL_TYPES 0x3fU
static bool
check_types(const struct pcc_instruction *program, size_t pc)
{
	const struct pcc_instruction *i = &program[pc];
	unsigned int taken = i->types, fall = i->types;
	if (i->types & ~ALL_TYPES)
		return false;
	if (i->op == PCC_DROP)
		return true;
	if (i->op == PCC_ACCEPT)
		return i->minimum >= 14 && !(i->types & ~3U);
	if (i->op == PCC_EQUAL && (i->argument == 12 || i->argument == 13)) {
		for (unsigned int t = 0; t < 6; t++) {
			/* -1 denotes a non-singleton class. Both paths remain
			 * possible when testing a single member of that class. */
			int value = i->argument == 12 ? (t < 3 ? 8 : -1) :
			    (t % 3 == 0 ? 0 : t % 3 == 1 ? 6 : -1);
			bool other = i->argument == 12 ? i->value != 8 :
			    i->value != 0 && i->value != 6;
			if (value == i->value)
				fall &= ~(1U << t);
			else if (value >= 0 || !other)
				taken &= ~(1U << t);
		}
	}
	return !(taken & ~program[i->target].types) &&
	    !(fall & ~program[pc + 1].types);
}

static bool
check(const struct pcc_instruction *program, size_t n, size_t pc, bool arguments)
{
	const struct pcc_instruction *i = &program[pc];
	unsigned int fallthrough = i->minimum;

	if (!i->rank || i->rank > n)
		return false;
	switch (i->op) {
	case PCC_DROP:
	case PCC_ACCEPT:
		return i->rank == 1 && !i->argument && !i->target && !i->value;
	case PCC_SHORT:
		if (i->value)
			return false;
		if (fallthrough < i->argument)
			fallthrough = i->argument;
		break;
	case PCC_EQUAL:
		if (i->argument >= i->minimum || (arguments && i->argument != 0))
			return false;
		break;
	case PCC_CLEAR:
	case PCC_SET:
		if (!arguments || !i->value || !i->argument || i->argument >= OS_PCC_INPUT_SIZE ||
		    i->argument >= i->minimum || i->target >= n || program[i->target].op != PCC_DROP)
			return false;
		break;
	default:
		return false;
	}
	return edge(program, n, i->target, i->minimum, i->rank) &&
	    edge(program, n, pc + 1, fallthrough, i->rank);
}

static bool
verify(struct pcc_program *out, const void *image, size_t size, bool syscalls)
{
	const uint8_t *p = image;
	if (!out)
		return false;
	struct pcc_instruction *program = out->code;
	out->count = 0;
	out->ipv4_arp = false;
	out->arguments = false;
	if (!p || size < 4 || p[0] != 'P' || p[1] != (syscalls ? 'S' : 'C') ||
	    p[2] != 'C' || (p[3] != 1 && p[3] != 2))
		return false;
	bool contract = !syscalls && p[3] == 2;
	bool arguments = syscalls && p[3] == 2;
	size_t stride = contract ? PCC_CONTRACT_RECORD_SIZE : PCC_RECORD_SIZE;
	if (size < 4 + stride || size > 4 + PCC_LIMIT * stride || (size - 4) % stride)
		return false;
	size_t n = (size - 4) / stride;
	p += 4;
	for (size_t pc = 0; pc < n; pc++, p += stride) {
		program[pc] = (struct pcc_instruction){
			.op = p[0], .value = p[1], .argument = read16(p + 2),
			.target = p[4], .rank = p[5], .minimum = read16(p + 6),
			.types = contract ? p[8] : 0
		};
	}
	if (program[0].minimum != 0 || (contract && program[0].types != ALL_TYPES))
		return false;
	for (size_t pc = 0; pc < n; pc++)
		if (!check(program, n, pc, arguments) || (contract && !check_types(program, pc)))
			return false;
	out->ipv4_arp = contract;
	out->arguments = arguments;
	out->count = n;
	return true;
}

bool
pcc_verify(struct pcc_program *out, const void *image, size_t size)
{
	return verify(out, image, size, false);
}

bool
pcc_verify_syscalls(struct pcc_program *out, const void *image, size_t size)
{
	return verify(out, image, size, true);
}

bool
pcc_evaluate(const struct pcc_program *program, const uint8_t *data, size_t length)
{
	if (!program->count || !data)
		return false;
	size_t pc = 0;
	for (size_t fuel = program->code[0].rank; fuel && pc < program->count; fuel--) {
		const struct pcc_instruction *i = &program->code[pc];
		switch (i->op) {
		case PCC_ACCEPT:
			return true;
		case PCC_SHORT:
			pc = length < i->argument ? i->target : pc + 1;
			break;
		case PCC_EQUAL:
			if (i->argument >= length)
				return false;
			pc = data[i->argument] == i->value ? i->target : pc + 1;
			break;
		case PCC_CLEAR:
		case PCC_SET:
			if (i->argument >= length)
				return false;
			pc = (data[i->argument] & i->value) == (i->op == PCC_SET ? i->value : 0) ?
			    pc + 1 : i->target;
			break;
		default:
			return false;
		}
	}
	return false;
}
