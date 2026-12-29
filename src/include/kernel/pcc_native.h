#ifndef KERNEL_PCC_NATIVE_H
#define KERNEL_PCC_NATIVE_H

#include "kernel/pcc_program.h"

#define PCC_BLOCK_SIZE 16U

struct pcc_text {
	uint8_t block[PCC_LIMIT][PCC_BLOCK_SIZE];
};

enum pcc_check {
	PCC_VALID,
	PCC_INVALID_ELF,
	PCC_INVALID_PROOF,
	PCC_INVALID_TEXT
};

/* Both outputs must be private, non-executable staging storage. Only
 * PCC_VALID allows publishing the checked copy. No relocations are needed. */
enum pcc_check pcc_verify_native(const void *image, size_t size,
    struct pcc_program *program, struct pcc_text *text);

typedef unsigned int (*pcc_entry)(const uint8_t *, size_t);

/* Loader only, before starting packet processing. The entry must point
 * to the verified RX mapping and remain pinned for the boot lifetime. */
void pcc_publish_native(const struct pcc_program *program, pcc_entry entry);

#endif
