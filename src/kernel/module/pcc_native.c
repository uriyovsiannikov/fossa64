#include <string.h>

#include "kernel/pcc_native.h"

/* A closed ELF64 ET_REL profile. Derive all geometry from the file length,
 * never follow input offsets, and compare the entire prefix, including the
 * null section, flags, unused fields, names and padding. */
struct elf_header {
	uint8_t ident[16];
	uint16_t type, machine;
	uint32_t version;
	uint64_t entry, phoff, shoff;
	uint32_t flags;
	uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct section {
	uint32_t name, type;
	uint64_t flags, address, offset, size;
	uint32_t link, info;
	uint64_t alignment, entry_size;
};

struct prefix {
	struct elf_header header;
	struct section sections[4];
	char names[32];
};

_Static_assert(sizeof(struct elf_header) == 64 && sizeof(struct section) == 64 &&
    sizeof(struct prefix) == 352, "PCC ELF64 layout");

static bool
canonical_header(const uint8_t *image, size_t blocks, size_t record_size)
{
	const size_t code_size = blocks * PCC_BLOCK_SIZE;
	const struct prefix expected = {
		.header = {
			.ident = {0x7f, 'E', 'L', 'F', 2, 1, 1},
			.type = 1, .machine = 62, .version = 1,
			.shoff = 64, .ehsize = 64, .shentsize = 64,
			.shnum = 4, .shstrndx = 1
		},
		.sections = {
			[1] = {.name = 1, .type = 3, .offset = 320, .size = 22,
			    .alignment = 1},
			[2] = {.name = 11, .type = 1, .flags = 6, .offset = sizeof(expected),
			    .size = code_size, .alignment = 16},
			[3] = {.name = 17, .type = 1, .offset = sizeof(expected) + code_size,
			    .size = 4 + blocks * record_size, .alignment = 1}
		},
		.names = "\0.shstrtab\0.text\0.pcc"
	};
	return memcmp(image, &expected, sizeof(expected)) == 0;
}

static uint32_t
word(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* System V AMD64: rdi = frame, rsi = length, eax = verdict. Every
 * conditional ends in a near branch to a certified block boundary. */
static bool
matches(const uint8_t *b, const struct pcc_instruction *i, size_t pc)
{
	static const uint8_t length_cmp[] = {0x90, 0x90, 0x90, 0x48, 0x81, 0xfe};
	static const uint8_t byte_cmp[] = {0x0f, 0xae, 0xe8, 0x80, 0xbf};
	uint32_t displacement = ((int)i->target - (int)pc - 1) * (int)PCC_BLOCK_SIZE;

	switch (i->op) {
	case PCC_DROP:
	case PCC_ACCEPT:
		/* mov eax, verdict; ret. Unreachable padding must trap. */
		if (b[0] != 0xb8 || word(b + 1) != i->op || b[5] != 0xc3)
			return false;
		for (size_t j = 6; j < PCC_BLOCK_SIZE; j++)
			if (b[j] != 0xcc)
				return false;
		return true;
	case PCC_SHORT:
		return !memcmp(b, length_cmp, sizeof(length_cmp)) &&
		    word(b + 6) == i->argument && b[10] == 0x0f &&
		    b[11] == 0x82 && word(b + 12) == displacement;
	case PCC_EQUAL:
		/* LFENCE immediately precedes the only allowed packet load. */
		return !memcmp(b, byte_cmp, sizeof(byte_cmp)) &&
		    word(b + 5) == i->argument && b[9] == i->value &&
		    b[10] == 0x0f && b[11] == 0x84 && word(b + 12) == displacement;
	default:
		return false;
	}
}

enum pcc_check
pcc_verify_native(const void *image, size_t size,
    struct pcc_program *program, struct pcc_text *text)
{
	const size_t fixed = sizeof(struct prefix) + 4;
	if (!image || !program || !text || size <= fixed)
		return PCC_INVALID_ELF;
	/* Some lengths allow both geometries. Only one can match the
	 * canonical section sizes, and the proof must have that exact count. */
	const size_t records[] = {PCC_RECORD_SIZE, PCC_CONTRACT_RECORD_SIZE};
	size_t n = 0;
	for (size_t j = 0; j < sizeof(records) / sizeof(records[0]); j++) {
		size_t stride = PCC_BLOCK_SIZE + records[j];
		if ((size - fixed) % stride || (size - fixed) / stride > PCC_LIMIT)
			continue;
		size_t blocks = (size - fixed) / stride;
		if (canonical_header(image, blocks, records[j])) {
			n = blocks;
			break;
		}
	}
	if (!n)
		return PCC_INVALID_ELF;
	const uint8_t *code = (const uint8_t *)image + sizeof(struct prefix);
	const uint8_t *proof = code + n * PCC_BLOCK_SIZE;
	if (!pcc_verify(program, proof, size - (size_t)(proof - (const uint8_t *)image)) ||
	    program->count != n)
		return PCC_INVALID_PROOF;

	/* Check the copy that would execute. Never re-read input after validation. */
	memcpy(text->block, code, n * PCC_BLOCK_SIZE);
	for (size_t pc = 0; pc < n; pc++)
		if (!matches(text->block[pc], &program->code[pc], pc))
			return PCC_INVALID_TEXT;
	return PCC_VALID;
}
