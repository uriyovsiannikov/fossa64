#ifndef ABI_PCC_H
#define ABI_PCC_H

/* ELF PT_NOTE with this owner and type carries a complete PSC image. */
#define OS_PCC_NOTE_NAME "Fossa64"
#define OS_PCC_LEGACY_NOTE_NAME "OpenSillicon"
#define OS_PCC_NOTE_TYPE 0x505343

#ifndef __ASSEMBLER__
#include <stdint.h>

/* PSC v1 sees only the native syscall number. PSC v2 appends the six
 * raw 64-bit arguments in little-endian order. Record sizes are unchanged. */
#define OS_PCC_SYSCALL_MAGIC "PSC\001"
#define OS_PCC_ARGUMENT_MAGIC "PSC\002"
#define OS_PCC_ARGUMENTS 6U
#define OS_PCC_INPUT_SIZE (1U + 8U * OS_PCC_ARGUMENTS)
#define OS_PCC_GUARD_LIMIT 16U
#define OS_PCC_LIMIT 128U
#define OS_PCC_RECORD_SIZE 8U
#define OS_PCC_SYSCALL_MAX (4U + OS_PCC_LIMIT * OS_PCC_RECORD_SIZE)

enum os_pcc_opcode {
	OS_PCC_DROP, OS_PCC_ACCEPT, OS_PCC_SHORT, OS_PCC_EQUAL,
	/* PSC v2 only. Jump directly to drop unless all selected bits of
	 * the argument byte are clear or set, respectively. */
	OS_PCC_CLEAR, OS_PCC_SET
};

struct os_pcc_record {
	uint8_t op, value;
	uint16_t argument;
	uint8_t target, rank;
	uint16_t minimum;
};

/* All guards for a number must hold. Arguments are indexed from zero. */
struct os_pcc_guard {
	uint32_t number;
	uint32_t argument;
	uint64_t mask;
	uint64_t expected;
};

/* A set bit permits dispatch only when all matching argument guards hold. */
#define OS_PCC_STATUS_VERSION 2U
struct os_pcc_status {
	uint32_t version;
	uint32_t active;
	uint64_t allowed[4];
	uint64_t denied_calls;
	uint64_t guard_count;
	struct os_pcc_guard guards[OS_PCC_GUARD_LIMIT];
};

#endif /* !__ASSEMBLER__ */
#endif
