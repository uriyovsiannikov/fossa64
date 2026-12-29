#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "abi/fcntl.h"
#include "abi/syscall.h"
#include "kernel/pcc_program.h"
#include "kernel/pcc_syscall.h"

/* A fixed-number branch followed by a single argument requirement. */
static const uint8_t template[] = {
	'P', 'S', 'C', 2,
	PCC_SHORT, 0, 49, 0, 5, 4, 0, 0,
	PCC_EQUAL, SYSCALL_OPENAT, 0, 0, 3, 3, 49, 0,
	PCC_ACCEPT, 0, 0, 0, 0, 1, 49, 0,
	PCC_CLEAR, 1, 48, 0, 5, 2, 49, 0,
	PCC_ACCEPT, 0, 0, 0, 0, 1, 49, 0,
	PCC_DROP, 0, 0, 0, 0, 1, 0, 0
};

static void
test_offsets(void)
{
	uint8_t sample[sizeof(template)];
	memcpy(sample, template, sizeof(sample));
	for (unsigned int op = PCC_CLEAR; op <= PCC_SET; op++) {
		for (unsigned int byte = 0; byte < 48; byte++) {
			for (unsigned int bit = 1; bit < 256; bit <<= 1) {
				struct pcc_program program;
				struct pcc_syscalls policy = {0};
				sample[28] = op;
				sample[29] = bit;
				sample[30] = 1 + byte;
				assert(pcc_verify_syscalls(&program, sample, sizeof(sample)));
				assert(pcc_syscall_restrict(&policy, sample, sizeof(sample)));
				assert(policy.count == 1 && policy.guards[0].argument == byte / 8);
				assert(!pcc_syscall_permits(&policy, SYSCALL_OPENAT, NULL));
				assert(pcc_syscall_permits(&policy, SYSCALL_READ, NULL));
				for (unsigned int value = 0; value < 256; value++) {
					uint8_t input[OS_PCC_INPUT_SIZE] = {SYSCALL_OPENAT};
					uint64_t args[OS_PCC_ARGUMENTS] = {0};
					args[byte / 8] = (uint64_t)value << ((byte % 8) * 8);
					input[byte + 1] = value;
					bool allow = ((value & bit) != 0) == (op == PCC_SET);
					assert(pcc_evaluate(&program, input, sizeof(input)) == allow);
					assert(pcc_syscall_permits(&policy, input[0], args) == allow);
				}
			}
		}
	}
}

static void
test_invalid(void)
{
	uint8_t sample[sizeof(template)];
	static const struct { unsigned int pos; uint8_t bad; } mutations[] = {
		{3, 1}, {3, 3}, {14, 1}, {28, 99}, {29, 0}, {30, 0}, {30, 49},
		{31, 1}, {32, 4}, {32, 6}, {32, 255}, {33, 1}, {34, 48},
		{13, SYSCALL_EXIT}, {13, SYSCALL_EXIT_GROUP}, {13, SYSCALL_SIGRETURN}
	};
	struct pcc_syscalls policy = {0};
	for (size_t i = 0; i < sizeof(mutations) / sizeof(*mutations); i++) {
		memcpy(sample, template, sizeof(sample));
		sample[mutations[i].pos] = mutations[i].bad;
		assert(!pcc_syscall_restrict(&policy, sample, sizeof(sample)));
		assert(!policy.active && !policy.count);
	}
	memcpy(sample, template, sizeof(sample));
	sample[1] = 'C';
	struct pcc_program program;
	assert(!pcc_verify(&program, sample, sizeof(sample)));
}

static void
test_intersection(void)
{
	struct pcc_syscalls p = {0};
	uint8_t sample[sizeof(template)];
	memcpy(sample, template, sizeof(sample));
	for (size_t i = 0; i < OS_PCC_GUARD_LIMIT; i++) {
		sample[13] = 32 + i;
		sample[30] = 1 + i;
		assert(pcc_syscall_restrict(&p, sample, sizeof(sample)));
		assert(pcc_syscall_restrict(&p, sample, sizeof(sample)));
		assert(p.count == i + 1);
	}
	struct pcc_syscalls previous;
	memcpy(&previous, &p, sizeof(p));
	sample[13] = 64;
	assert(!pcc_syscall_restrict(&p, sample, sizeof(sample)));
	assert(!memcmp(&p, &previous, sizeof(p)));
	/* Requiring two different values for a bit denies only that call. */
	sample[13] = 32;
	sample[28] = PCC_SET;
	sample[30] = 1;
	assert(pcc_syscall_restrict(&p, sample, sizeof(sample)));
	assert(p.count == OS_PCC_GUARD_LIMIT - 1);
	assert(!pcc_syscall_allowed(&p, 32) && !pcc_syscall_guarded(&p, 32));
	assert(pcc_syscall_guarded(&p, 33));
	sample[13] = 64;
	assert(pcc_syscall_restrict(&p, sample, sizeof(sample)));
	assert(p.count == OS_PCC_GUARD_LIMIT);
}

static void
test_open(const char *path)
{
	uint8_t image[OS_PCC_SYSCALL_MAX];
	FILE *file = fopen(path, "rb");
	assert(file);
	size_t size = fread(image, 1, sizeof(image), file);
	assert(feof(file) && !fclose(file));
	struct pcc_program program;
	struct pcc_syscalls p = {0};
	assert(pcc_verify_syscalls(&program, image, size));
	assert(pcc_syscall_restrict(&p, image, size));
	uint64_t mask = OS_O_WRONLY | OS_O_RDWR | OS_O_CREAT | OS_O_TRUNC | OS_O_APPEND;
	assert(p.count == 1 && p.guards[0].mask == mask && !p.guards[0].expected);
	for (uint64_t flags = 0; flags < 1U << 20; flags++) {
		uint64_t args[OS_PCC_ARGUMENTS] = {0, 0, flags};
		uint8_t input[OS_PCC_INPUT_SIZE] = {SYSCALL_OPENAT};
		memcpy(input + 1, args, sizeof(args));
		bool allow = !(flags & mask);
		assert(pcc_evaluate(&program, input, sizeof(input)) == allow);
		assert(pcc_syscall_permits(&p, input[0], args) == allow);
	}
}

int
main(int argc, char **argv)
{
	assert(argc == 2);
	test_offsets();
	test_invalid();
	test_intersection();
	test_open(argv[1]);
	puts("PSC v2: 384 bits, open flags, specialization and guard intersections passed");
	return 0;
}
