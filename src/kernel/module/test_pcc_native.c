#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "kernel/pcc.h"
#include "kernel/pcc_native.h"

typedef unsigned int (*filter_fn)(const uint8_t *, size_t);

static size_t
read_file(const char *path, uint8_t *bytes, size_t capacity)
{
	FILE *file = fopen(path, "rb");
	assert(file);
	size_t n = fread(bytes, 1, capacity, file);
	assert(n && n < capacity && feof(file));
	assert(fclose(file) == 0);
	return n;
}

static void
test_object(uint8_t *image, size_t size, size_t proof_size)
{
	struct pcc_program program;
	struct pcc_text staging;
	assert(pcc_verify_native(image, size, &program, &staging) == PCC_VALID);
	assert(pcc_verify_native(image, SIZE_MAX, &program, &staging) == PCC_INVALID_ELF);
	for (size_t i = 0; i < size; i++)
		assert(pcc_verify_native(image, i, &program, &staging) != PCC_VALID);
	assert(pcc_verify_native(image, size + 1, &program, &staging) == PCC_INVALID_ELF);
	/* Changing one bit of the layout or code while leaving the certificate
	 * intact must fail. Equivalent certificates need not be byte-identical. */
	for (size_t i = 0; i < size - proof_size; i++) {
		for (unsigned bit = 1; bit <= 128; bit <<= 1) {
			image[i] ^= bit;
			assert(pcc_verify_native(image, size, &program, &staging) ==
			    (i < 352 ? PCC_INVALID_ELF : PCC_INVALID_TEXT));
			image[i] ^= bit;
		}
	}
	uint8_t *rank = &image[size - proof_size + 9];
	uint8_t saved = *rank;
	*rank = 0;
	assert(pcc_verify_native(image, size, &program, &staging) == PCC_INVALID_PROOF);
	*rank = saved;
}

/* The certified machine code has no compiler-generated type prefix before
 * its entry point. Keep memory and arithmetic checks on the host harness. */
#ifdef __clang__
__attribute__((no_sanitize("function")))
#endif
static void
compare(filter_fn native, uint8_t *end, size_t length)
{
	const uint8_t *p = end - length;
	assert(native(p, length) == (unsigned int)pcc_accept(p, length));
}

int
main(int argc, char **argv)
{
	assert(argc == 3);
	uint8_t storage[4096], proof[2048];
	uint8_t *image = storage + 1;
	size_t size = read_file(argv[1], image, sizeof(storage) - 1);
	size_t proof_size = read_file(argv[2], proof, sizeof(proof));
	assert(size > proof_size && !memcmp(image + size - proof_size, proof, proof_size));
	assert(pcc_install(proof, proof_size, proof[3] == 2));
	test_object(image, size, proof_size);

	size_t page = (size_t)sysconf(_SC_PAGESIZE);
	assert(page == 4096);
	struct pcc_text *code = mmap(NULL, page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(code != MAP_FAILED);
	memset(code, 0xcc, page);
	struct pcc_program program;
	assert(pcc_verify_native(image, size, &program, code) == PCC_VALID);
	memset(image, 0, size);
	assert(mprotect(code, page, PROT_READ | PROT_EXEC) == 0);
	filter_fn native = (filter_fn)(void *)code;

	/* Position every packet immediately before an inaccessible guard page. */
	const size_t max = 65536;
	uint8_t *frames = mmap(NULL, max + page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(frames != MAP_FAILED);
	uint8_t *end = frames + max;
	assert(mprotect(end, page, PROT_NONE) == 0);
	for (size_t i = 0; i < max; i++)
		frames[i] = (uint8_t)(i * 73U);
	for (size_t len = 0; len <= max; len++)
		compare(native, end, len);
	for (unsigned type = 0; type <= 65535; type++) {
		end[-2] = type >> 8;
		end[-1] = type;
		compare(native, end, 14);
	}
	assert(munmap(frames, max + page) == 0);
	assert(munmap(code, page) == 0);
	puts("PCC native: layout, text, proof, guard page and VM equivalence passed");
	return 0;
}
