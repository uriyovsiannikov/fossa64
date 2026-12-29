/* Linked with the mixed PSC v2 policy in both static and PIE musl tests. */
#include "abi/fcntl.h"
#include "abi/syscall.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern long __os_raw(long,long,long,long,long,long,long);

static long early_abi, early_network, early_truncate, early_read;

__attribute__((constructor))
static void before_main(void)
{
 early_abi=__os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0);
 early_network=__os_raw(SYSCALL_ICMP_ECHO,0,0,0,0,0,0);
 /* Both paths are null. A permitted call reaches the argument validator. */
 early_truncate=__os_raw(SYSCALL_OPENAT,OS_AT_FDCWD,0,OS_O_TRUNC,0,0,0);
 early_read=__os_raw(SYSCALL_OPENAT,OS_AT_FDCWD,0,OS_O_CLOEXEC,0,0,0);
}

int main(int argc, char **argv)
{
 int initial=getpid()==1;
 if(!initial && argc!=2) return 101;
 long expected=!initial && !strcmp(argv[1],"inherited") ? -EPERM : (long)SYSCALL_ABI_VERSION;
 if(early_network!=-EPERM || early_abi!=expected) return 102;
 if(early_truncate!=-EPERM || early_read!=-EFAULT) return 104;
 if(__os_raw(SYSCALL_SOCKET,0,0,0,0,0,0)!=-EPERM ||
    __os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0)!=expected) return 103;
 if(initial) {
  puts("PSC_INIT_PASS");
  return 0;
 }
 return 42;
}
