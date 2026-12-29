#ifndef ABI_SIGNAL_H
#define ABI_SIGNAL_H

#include <stdint.h>

#define OS_SA_NOCLDSTOP 0x00000001ULL
#define OS_SA_ONSTACK 0x08000000ULL
#define OS_SA_RESTART 0x10000000ULL
#define OS_SA_NODEFER 0x40000000ULL
#define OS_SA_RESETHAND 0x80000000ULL
#define OS_SA_SUPPORTED (OS_SA_NOCLDSTOP | OS_SA_ONSTACK | OS_SA_RESTART | \
    OS_SA_NODEFER | OS_SA_RESETHAND)
// native masks use bit signo, rather than Linux's bit signo-1
struct os_signal_action {
	uint64_t handler;
	uint64_t restorer;
	uint64_t mask;
	uint64_t flags;
};

#define OS_SIG_BLOCK 0
#define OS_SIG_UNBLOCK 1
#define OS_SIG_SETMASK 2

#endif
