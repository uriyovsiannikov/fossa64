#ifndef KERNEL_PCC_PROGRAM_H
#define KERNEL_PCC_PROGRAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/pcc.h"

#define PCC_LIMIT OS_PCC_LIMIT
#define PCC_RECORD_SIZE OS_PCC_RECORD_SIZE
#define PCC_CONTRACT_RECORD_SIZE 9U

enum pcc_opcode {
	PCC_DROP = OS_PCC_DROP, PCC_ACCEPT = OS_PCC_ACCEPT,
	PCC_SHORT = OS_PCC_SHORT, PCC_EQUAL = OS_PCC_EQUAL,
	PCC_CLEAR = OS_PCC_CLEAR, PCC_SET = OS_PCC_SET
};

struct pcc_instruction {
	uint8_t op, value;
	uint16_t argument;
	uint8_t target, rank;
	uint16_t minimum;
	uint8_t types;
};

struct pcc_program {
	size_t count;
	bool ipv4_arp;
	bool arguments;
	struct pcc_instruction code[PCC_LIMIT];
};

/* Private scratch space, never a published program. Failure clears count. */
bool pcc_verify(struct pcc_program *out, const void *image, size_t size);
bool pcc_verify_syscalls(struct pcc_program *out, const void *image, size_t size);
/* Only evaluate a private or immutable successfully verified program. */
bool pcc_evaluate(const struct pcc_program *program, const uint8_t *data,
    size_t length);

#endif
