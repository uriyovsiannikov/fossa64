#ifndef ABI_PCC_H
#define ABI_PCC_H

/* ELF PT_NOTE with this owner and type carries a complete PSC image. */
#define OS_PCC_NOTE_NAME "OpenSillicon"
#define OS_PCC_NOTE_TYPE 0x505343

#ifndef __ASSEMBLER__
#include <stdint.h>

/* PSC version 1. Each instruction carries the proof for its own entry.
 * The only input byte is the native syscall number. All u16s are LE. */
#define OS_PCC_SYSCALL_MAGIC "PSC\001"
#define OS_PCC_LIMIT 128U
#define OS_PCC_RECORD_SIZE 8U
#define OS_PCC_SYSCALL_MAX (4U + OS_PCC_LIMIT * OS_PCC_RECORD_SIZE)

enum os_pcc_opcode { OS_PCC_DROP, OS_PCC_ACCEPT, OS_PCC_SHORT, OS_PCC_EQUAL };

struct os_pcc_record {
	uint8_t op, value;
	uint16_t argument;
	uint8_t target, rank;
	uint16_t minimum;
};

/* kern.pcc returns the calling process's effective syscall mask. A set
 * bit permits entry into the usual syscall handler and permission checks. */
#define OS_PCC_STATUS_VERSION 1U
struct os_pcc_status {
	uint32_t version;
	uint32_t active;
	uint64_t allowed[4];
	uint64_t denied_calls;
};

#endif /* !__ASSEMBLER__ */
#endif
