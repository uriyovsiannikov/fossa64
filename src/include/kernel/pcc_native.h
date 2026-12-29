#ifndef KERNEL_PCC_NATIVE_H
#define KERNEL_PCC_NATIVE_H

#include "kernel/pcc_program.h"

#define PCC_BLOCK_SIZE 16U
#define PCC_EXTRA_LIMIT 4U

struct pcc_text {
	uint8_t block[PCC_LIMIT][PCC_BLOCK_SIZE];
};

enum pcc_check {
	PCC_VALID,
	PCC_INVALID_ELF,
	PCC_INVALID_PROOF,
	PCC_INVALID_TEXT
};

// both outputs must be private, non executable staging storage. only
// PCC_VALID allows publishing the checked copy. no relocations are needed
enum pcc_check pcc_verify_native(const void *image, size_t size,
    struct pcc_program *program, struct pcc_text *text);

typedef unsigned int (*pcc_entry)(const uint8_t *, size_t);

// loader only. the first policy is set before SMP. the module lock
// serializes later additions. every published entry must stay pinned
bool pcc_publish_native(const struct pcc_program *program, pcc_entry entry,
    bool additional);

#endif
