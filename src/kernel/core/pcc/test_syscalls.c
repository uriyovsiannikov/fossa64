#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "abi/syscall.h"
#include "kernel/pcc_syscall.h"
#include "kernel/pcc_program.h"

int
main(void)
{
	uint8_t code[] = {
		'P', 'S', 'C', 1,
		PCC_SHORT, 0, 1, 0, 3, 3, 0, 0,
		PCC_EQUAL, 0, 0, 0, 3, 2, 1, 0,
		PCC_ACCEPT, 0, 0, 0, 0, 1, 1, 0,
		PCC_DROP, 0, 0, 0, 0, 1, 0, 0
	};
	uint8_t all[] = {'P','S','C',1, PCC_ACCEPT,0,0,0,0,1,0,0};
	struct pcc_program rejected;
	struct pcc_syscalls policy = {0};
	assert(!pcc_verify(&rejected, code, sizeof(code)));
	assert(!pcc_syscall_restrict(&policy, NULL, sizeof(code)));
	for (size_t size = 0; size < sizeof(code); size++)
		assert(!pcc_syscall_restrict(&policy, code, size));
	code[1] = 'C';
	assert(!pcc_syscall_restrict(&policy, code, sizeof(code)));
	code[1] = 'S';
	assert(!policy.active);

	for (unsigned int deny = 0; deny < 256; deny++) {
		code[13] = deny;
		bool mandatory = deny == SYSCALL_EXIT || deny == SYSCALL_EXIT_GROUP ||
		    deny == SYSCALL_SIGRETURN;
		struct pcc_syscalls current = {0};
		assert(pcc_syscall_restrict(&current, code, sizeof(code)) == !mandatory);
		assert(current.active == !mandatory);
		assert(pcc_syscall_restrict(&current, all, sizeof(all)));
		for (unsigned int i = 0; i < 256; i++)
			assert(pcc_syscall_allowed(&current, i) == (mandatory || i != deny));
		assert(!pcc_syscall_allowed(&current, 256));
		assert(!pcc_syscall_allowed(&current, UINT64_MAX));
		/* Install on the same policy repeatedly. Failed and permissive
		 * updates cannot restore a denied bit. */
		assert(pcc_syscall_restrict(&policy, code, sizeof(code)) == !mandatory);
		assert(pcc_syscall_restrict(&policy, all, sizeof(all)));
	}
	memset(code, 0, sizeof(code));
	assert(!pcc_syscall_restrict(&policy, code, sizeof(code)));
	for (unsigned int i = 0; i < 256; i++)
		assert(pcc_syscall_allowed(&policy, i) ==
		    (i == SYSCALL_EXIT || i == SYSCALL_EXIT_GROUP || i == SYSCALL_SIGRETURN));
	puts("PSC: all syscall IDs, mandatory calls, domain isolation and monotonicity passed");
	return 0;
}
