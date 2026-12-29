#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "abi/pcc.h"
#include "abi/syscall.h"
#include "kernel/pcc_syscall.h"

static void
put32(uint8_t *p, uint32_t v)
{
	for (size_t i = 0; i < 4; i++)
		p[i] = v >> (8 * i);
}

static void
check_alignment(size_t alignment, const char *owner, size_t namesz)
{
	const uint8_t proof[] = {
		'P', 'S', 'C', 1,
		OS_PCC_SHORT, 0, 1, 0, 3, 3, 0, 0,
		OS_PCC_EQUAL, SYSCALL_SOCKET, 0, 0, 3, 2, 1, 0,
		OS_PCC_ACCEPT, 0, 0, 0, 0, 1, 1, 0,
		OS_PCC_DROP, 0, 0, 0, 0, 1, 0, 0
	};
	uint8_t bytes[192] = {0};
	/* An unrelated note preceding the certificate must be skipped. */
	uint8_t *n = bytes + 16;
	put32(bytes, 4);
	put32(bytes + 8, 1);
	memcpy(bytes + 12, "GNU", 4);
	size_t desc = (12 + namesz + alignment - 1) & ~(alignment - 1);
	size_t len = (desc + sizeof(proof) + alignment - 1) & ~(alignment - 1);
	put32(n, namesz);
	put32(n + 4, sizeof(proof));
	put32(n + 8, OS_PCC_NOTE_TYPE);
	memcpy(n + 12, owner, namesz);
	memcpy(n + desc, proof, sizeof(proof));
	struct pcc_syscalls policy = {0};
	assert(pcc_syscall_notes(&policy, bytes, 16, alignment) && !policy.active);
	for (size_t cut = 1; cut < len; cut++)
		assert(!pcc_syscall_notes(&policy, n, cut, alignment) && !policy.active);
	assert(!pcc_syscall_notes(&policy, n, len, 16));
	for (size_t i = 0; i < 8; i++) {
		uint8_t old = n[i];
		n[i] = 255;
		assert(!pcc_syscall_notes(&policy, n, len, alignment));
		n[i] = old;
	}
	for (size_t i = 12; i < 12 + namesz; i++) {
		n[i] ^= 1;
		assert(!pcc_syscall_notes(&policy, n, len, alignment));
		n[i] ^= 1;
	}
	for (size_t i = 0; i < 4; i++) {
		n[desc + i] ^= 1;
		assert(!pcc_syscall_notes(&policy, n, len, alignment));
		n[desc + i] ^= 1;
	}
	memcpy(n + len, n, len);
	assert(!pcc_syscall_notes(&policy, n, 2 * len, alignment) && !policy.active);
	assert(!pcc_syscall_notes(&policy, n, len + 1, alignment) && !policy.active);
	assert(pcc_syscall_notes(&policy, bytes, 16 + len, alignment));
	assert(!pcc_syscall_notes(&policy, n, len, alignment));
	memset(bytes, 0, sizeof(bytes));
	for (unsigned int id = 0; id < 256; id++)
		assert(pcc_syscall_allowed(&policy, id) == (id != SYSCALL_SOCKET));
}

int
main(void)
{
	check_alignment(4, OS_PCC_NOTE_NAME, sizeof(OS_PCC_NOTE_NAME));
	check_alignment(8, OS_PCC_NOTE_NAME, sizeof(OS_PCC_NOTE_NAME));
	check_alignment(4, OS_PCC_LEGACY_NOTE_NAME, sizeof(OS_PCC_LEGACY_NOTE_NAME));
	check_alignment(8, OS_PCC_LEGACY_NOTE_NAME, sizeof(OS_PCC_LEGACY_NOTE_NAME));
	puts("PSC notes: alignment, lengths, owner, truncation and duplicates passed");
	return 0;
}
