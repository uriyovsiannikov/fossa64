/* Linked with the netcalls policy in both static and PIE musl tests. */
#include "abi/syscall.h"
#include <errno.h>
#include <string.h>

extern long __os_raw(long,long,long,long,long,long,long);

static long early_abi, early_network;

__attribute__((constructor))
static void before_main(void)
{
 early_abi=__os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0);
 early_network=__os_raw(SYSCALL_ICMP_ECHO,0,0,0,0,0,0);
}

int main(int argc, char **argv)
{
 if(argc!=2) return 101;
 long expected=!strcmp(argv[1],"inherited") ? -EPERM : (long)SYSCALL_ABI_VERSION;
 if(early_network!=-EPERM || early_abi!=expected) return 102;
 if(__os_raw(SYSCALL_SOCKET,0,0,0,0,0,0)!=-EPERM ||
    __os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0)!=expected) return 103;
 return 42;
}
